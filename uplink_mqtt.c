// Uplink: MQTT (QoS 1) to a broker; bridge/aqm_bridge.py stores the data.
// Build with -DAQM_UPLINK=MQTT.
//
//   <root>/<device>/telemetry       readings (JSON, QoS 1)
//   <root>/<device>/status          "online" / "offline" (retained, LWT)
//   <root>/<device>/cmd/interval    write a number of seconds to change rate

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"

#include "lwip/apps/mqtt.h"
#include "lwip/apps/mqtt_priv.h"
#include "lwip/dns.h"

#include "aqm_config.h"
#include "payload.h"
#include "sample_queue.h"
#include "secrets.h"  // MQTT_SERVER_HOST/PORT, MQTT_TLS, credentials
#include "uplink.h"

#ifndef MQTT_TLS
#define MQTT_TLS 0
#endif
#if !defined(MQTT_SERVER_HOST) || !defined(MQTT_SERVER_PORT)
#error "Set MQTT_SERVER_HOST and MQTT_SERVER_PORT in secrets.h"
#endif

#if MQTT_TLS
#include "lwip/altcp_tls.h"
#include "mbedtls/ssl.h"
#endif

#define TOPIC_TELEMETRY AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/telemetry"
#define TOPIC_STATUS    AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/status"
#define TOPIC_CMD       AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/cmd/#"
#define TOPIC_CMD_INTERVAL AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/cmd/interval"

#define BACKOFF_MIN_MS 2000
#define BACKOFF_MAX_MS 60000
#define PUBACK_TIMEOUT_MS 20000

typedef enum { ST_DOWN, ST_DNS, ST_DNS_WAIT, ST_START, ST_CONNECTING, ST_UP } state_t;

static struct {
    state_t state;
    absolute_time_t retry_at;
    uint32_t backoff_ms;
    const char *boot_id;

    mqtt_client_t *mqtt;
#if MQTT_TLS
    struct altcp_tls_config *tls;
#endif
    ip_addr_t broker_ip;

    bool inflight;
    uint32_t inflight_seq;
    absolute_time_t inflight_deadline;
    uint32_t published;

    bool rx_is_interval;
    char rx_buf[32];
    size_t rx_len;
} m;

static void retry_later(const char *why) {
    printf("%s, retrying in %lu ms\n", why, (unsigned long)m.backoff_ms);
    m.state = ST_DNS;
    m.retry_at = make_timeout_time_ms(m.backoff_ms);
    m.backoff_ms = MIN(m.backoff_ms * 2, BACKOFF_MAX_MS);
}

// ---------------------------------------------------------------------------
// MQTT callbacks
// ---------------------------------------------------------------------------
static void on_publish_done(void *arg, err_t err) {
    if (err == ERR_OK) {
        // pop_through: safe even if the queue overflowed meanwhile
        queue_pop_through(m.inflight_seq);
        m.published++;
    } else {
        printf("publish seq %lu failed: %d\n", (unsigned long)m.inflight_seq, err);
    }
    m.inflight = false;
}

static void on_sub_done(void *arg, err_t err) {
    printf("subscribe %s: %d\n", TOPIC_CMD, err);
}

static void on_incoming_publish(void *arg, const char *topic, u32_t tot_len) {
    m.rx_is_interval = strcmp(topic, TOPIC_CMD_INTERVAL) == 0;
    m.rx_len = 0;
}

static void on_incoming_data(void *arg, const u8_t *data, u16_t len, u8_t flags) {
    size_t n = MIN((size_t)len, sizeof(m.rx_buf) - 1 - m.rx_len);
    memcpy(m.rx_buf + m.rx_len, data, n);
    m.rx_len += n;
    if (!(flags & MQTT_DATA_FLAG_LAST)) return;
    m.rx_buf[m.rx_len] = 0;
    if (m.rx_is_interval) aqm_set_interval((uint32_t)strtol(m.rx_buf, NULL, 10));
}

static void on_connection(mqtt_client_t *client, void *arg, mqtt_connection_status_t status) {
    if (status == MQTT_CONNECT_ACCEPTED) {
        printf("MQTT connected\n");
        m.state = ST_UP;
        m.backoff_ms = BACKOFF_MIN_MS;
        m.inflight = false;
        mqtt_sub_unsub(client, TOPIC_CMD, 1, on_sub_done, NULL, 1);
        static const char online[] = "online";
        mqtt_publish(client, TOPIC_STATUS, online, sizeof(online) - 1, 1, 1, NULL, NULL);
    } else {
        // lwIP drops pending requests without calling their callbacks
        m.inflight = false;
        char why[48];
        snprintf(why, sizeof(why), "MQTT disconnected (status %d)", status);
        retry_later(why);
    }
}

static void on_dns(const char *name, const ip_addr_t *ip, void *arg) {
    if (m.state != ST_DNS_WAIT) return;  // stale answer
    if (ip) {
        m.broker_ip = *ip;
        m.state = ST_START;
    } else {
        retry_later("DNS lookup failed");
    }
}

static void start_connect(void) {
    struct mqtt_connect_client_info_t ci;
    memset(&ci, 0, sizeof(ci));
    ci.client_id = AQM_DEVICE_ID;
#ifdef AQM_MQTT_USER
    ci.client_user = AQM_MQTT_USER;
    ci.client_pass = AQM_MQTT_PASS;
#endif
    ci.keep_alive = AQM_MQTT_KEEPALIVE_S;
    ci.will_topic = TOPIC_STATUS;
    ci.will_msg = "offline";
    ci.will_qos = 1;
    ci.will_retain = 1;
#if MQTT_TLS
    ci.tls_config = m.tls;
#endif
    printf("MQTT connecting to %s:%d (tls=%d)\n", MQTT_SERVER_HOST, MQTT_SERVER_PORT, MQTT_TLS);
    if (mqtt_client_connect(m.mqtt, &m.broker_ip, MQTT_SERVER_PORT, on_connection, NULL, &ci) !=
        ERR_OK) {
        retry_later("mqtt_client_connect failed");
        return;
    }
#if MQTT_TLS
    // SNI + hostname verification (before the handshake starts)
    mbedtls_ssl_set_hostname(altcp_tls_context(m.mqtt->conn), MQTT_SERVER_HOST);
#endif
    m.state = ST_CONNECTING;
}

static void publish_next(void) {
    if (m.inflight) {
        if (time_reached(m.inflight_deadline)) {
            printf("PUBACK timeout for seq %lu\n", (unsigned long)m.inflight_seq);
            m.inflight = false;  // resend; the database de-duplicates
        }
        return;
    }
    const aqm_sample_t *s = queue_peek();
    if (!s) return;

    char json[96 + AQM_MAX_FIELDS * 40];
    int len = payload_json(json, sizeof(json), AQM_DEVICE_ID, m.boot_id, s);
    if (len < 0) {
        printf("payload too large, dropping seq %lu\n", (unsigned long)s->seq);
        queue_pop();
        return;
    }
    if (mqtt_publish(m.mqtt, TOPIC_TELEMETRY, json, (u16_t)len, 1, 0, on_publish_done, NULL) ==
        ERR_OK) {
        m.inflight = true;
        m.inflight_seq = s->seq;
        m.inflight_deadline = make_timeout_time_ms(PUBACK_TIMEOUT_MS);
    }  // ERR_MEM: output buffer full, retry next loop
}

// ---------------------------------------------------------------------------
void uplink_init(const char *boot_id) {
    m.boot_id = boot_id;
    m.backoff_ms = BACKOFF_MIN_MS;
    m.mqtt = mqtt_client_new();
    if (!m.mqtt) printf("mqtt_client_new failed\n");
    else mqtt_set_inpub_callback(m.mqtt, on_incoming_publish, on_incoming_data, NULL);

#if MQTT_TLS
#if defined(CRYPTO_CA) && defined(CRYPTO_KEY) && defined(CRYPTO_CERT)
    m.tls = altcp_tls_create_config_client_2wayauth(
        (const u8_t *)CRYPTO_CA, sizeof(CRYPTO_CA), (const u8_t *)CRYPTO_KEY, sizeof(CRYPTO_KEY),
        (const u8_t *)"", 0, (const u8_t *)CRYPTO_CERT, sizeof(CRYPTO_CERT));
#elif defined(CRYPTO_CA)
    m.tls = altcp_tls_create_config_client((const u8_t *)CRYPTO_CA, sizeof(CRYPTO_CA));
#else
#error "MQTT_TLS=1 needs at least CRYPTO_CA in secrets.h"
#endif
    if (!m.tls) printf("TLS config failed\n");
#endif
    printf("uplink: MQTT %s:%d\n", MQTT_SERVER_HOST, MQTT_SERVER_PORT);
}

void uplink_step(bool wifi_up) {
    if (!m.mqtt) return;
    if (!wifi_up) {
        if (m.state != ST_DOWN) {
            mqtt_disconnect(m.mqtt);  // also aborts a pending connect, no callback
            m.inflight = false;
            m.state = ST_DOWN;
        }
        return;
    }
    switch (m.state) {
    case ST_DOWN:
        m.state = ST_DNS;
        m.retry_at = get_absolute_time();
        break;
    case ST_DNS: {
        if (!time_reached(m.retry_at)) break;
        m.state = ST_DNS_WAIT;
        err_t err = dns_gethostbyname(MQTT_SERVER_HOST, &m.broker_ip, on_dns, NULL);
        if (err == ERR_OK) start_connect();
        else if (err != ERR_INPROGRESS) retry_later("DNS request failed");
        break;
    }
    case ST_START:
        start_connect();
        break;
    case ST_UP:
        publish_next();
        break;
    case ST_DNS_WAIT:
    case ST_CONNECTING:
        break;
    }
}

bool uplink_handshaking(void) { return MQTT_TLS && m.state == ST_CONNECTING; }
bool uplink_healthy(void) { return m.state == ST_UP; }
uint32_t uplink_sent_count(void) { return m.published; }
const char *uplink_name(void) { return "mqtt"; }
