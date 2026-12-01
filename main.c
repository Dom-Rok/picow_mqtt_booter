// Air-quality monitor firmware for the Raspberry Pi Pico W.
//
//   sensors --(every N s)--> RAM queue --(MQTT QoS1, when online)--> broker
//
// Readings are only removed from the queue after the broker acknowledged
// them, so WiFi or broker outages don't lose data (up to AQM_QUEUE_LEN).
// WiFi, DNS and MQTT are all reconnected automatically with backoff.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "pico/stdlib.h"

#include "lwip/apps/mqtt.h"
#include "lwip/apps/mqtt_priv.h"
#include "lwip/apps/sntp.h"
#include "lwip/dns.h"

#include "aqm_config.h"
#include "payload.h"
#include "sample_queue.h"
#include "sensors.h"
#include "time_sync.h"

#include "crypto_consts.h"  // broker host/port, TLS material, credentials

#ifndef MQTT_TLS
#define MQTT_TLS 0
#endif

#if MQTT_TLS
#include "lwip/altcp_tls.h"
#include "mbedtls/ssl.h"
#endif

#ifndef AQM_WATCHDOG_MS
#define AQM_WATCHDOG_MS 8000  // 0 disables; reboots the board if the loop hangs
#endif

#define TOPIC_TELEMETRY AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/telemetry"
#define TOPIC_STATUS    AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/status"
#define TOPIC_CMD       AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/cmd/#"
#define TOPIC_CMD_INTERVAL AQM_TOPIC_ROOT "/" AQM_DEVICE_ID "/cmd/interval"

#define BACKOFF_MIN_MS 2000
#define BACKOFF_MAX_MS 60000
#define PUBACK_TIMEOUT_MS 20000

typedef enum {
    ST_WIFI_DOWN,
    ST_WIFI_JOINING,
    ST_DNS,
    ST_DNS_WAIT,
    ST_MQTT_START,
    ST_MQTT_CONNECTING,
    ST_MQTT_UP,
} state_t;

static struct {
    state_t state;
    absolute_time_t retry_at;
    uint32_t backoff_ms;

    mqtt_client_t *mqtt;
#if MQTT_TLS
    struct altcp_tls_config *tls;
#endif
    ip_addr_t broker_ip;

    bool inflight;
    uint32_t inflight_seq;
    absolute_time_t inflight_deadline;
    uint32_t published;

    uint32_t interval_s;
    uint32_t seq;
    absolute_time_t next_sample_at;
    char boot_id[9];
    bool sntp_started;

    // inbound command buffer
    bool rx_is_interval;
    char rx_buf[32];
    size_t rx_len;
} app;

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
static void retry_later(state_t st, const char *why) {
    printf("%s, retrying in %lu ms\n", why, (unsigned long)app.backoff_ms);
    app.state = st;
    app.retry_at = make_timeout_time_ms(app.backoff_ms);
    app.backoff_ms = MIN(app.backoff_ms * 2, BACKOFF_MAX_MS);
}

static bool wifi_link_up(void) {
    return cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP;
}

static void set_led(bool on) {
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on);
}

// ---------------------------------------------------------------------------
// MQTT callbacks (run from cyw43_arch_poll())
// ---------------------------------------------------------------------------
static void on_publish_done(void *arg, err_t err) {
    if (err == ERR_OK) {
        const aqm_sample_t *head = queue_peek();
        // only pop if the head is still the message we sent (the queue may
        // have overflowed and dropped it in the meantime)
        if (head && head->seq == app.inflight_seq) queue_pop();
        app.published++;
    } else {
        printf("publish seq %lu failed: %d\n", (unsigned long)app.inflight_seq, err);
    }
    app.inflight = false;
}

static void on_sub_done(void *arg, err_t err) {
    printf("subscribe %s: %d\n", TOPIC_CMD, err);
}

static void on_incoming_publish(void *arg, const char *topic, u32_t tot_len) {
    app.rx_is_interval = strcmp(topic, TOPIC_CMD_INTERVAL) == 0;
    app.rx_len = 0;
    printf("cmd: %s (%lu bytes)\n", topic, (unsigned long)tot_len);
}

static void on_incoming_data(void *arg, const u8_t *data, u16_t len, u8_t flags) {
    size_t room = sizeof(app.rx_buf) - 1 - app.rx_len;
    size_t n = MIN((size_t)len, room);
    memcpy(app.rx_buf + app.rx_len, data, n);
    app.rx_len += n;
    if (!(flags & MQTT_DATA_FLAG_LAST)) return;

    app.rx_buf[app.rx_len] = 0;
    if (app.rx_is_interval) {
        long v = strtol(app.rx_buf, NULL, 10);
        if (v >= 5 && v <= 3600) {
            app.interval_s = (uint32_t)v;
            app.next_sample_at = make_timeout_time_ms(app.interval_s * 1000);
            printf("sample interval set to %lu s\n", (unsigned long)app.interval_s);
        } else {
            printf("ignoring interval '%s' (allowed 5..3600)\n", app.rx_buf);
        }
    }
}

static void on_connection(mqtt_client_t *client, void *arg, mqtt_connection_status_t status) {
    if (status == MQTT_CONNECT_ACCEPTED) {
        printf("MQTT connected\n");
        app.state = ST_MQTT_UP;
        app.backoff_ms = BACKOFF_MIN_MS;
        app.inflight = false;
        set_led(true);

        mqtt_sub_unsub(client, TOPIC_CMD, 1, on_sub_done, NULL, 1);
        static const char online[] = "online";
        mqtt_publish(client, TOPIC_STATUS, online, sizeof(online) - 1, 1, 1, NULL, NULL);
    } else {
        // lwIP drops pending requests on disconnect without calling their
        // callbacks, so the in-flight sample must be resent.
        app.inflight = false;
        set_led(false);
        char why[48];
        snprintf(why, sizeof(why), "MQTT disconnected (status %d)", status);
        retry_later(wifi_link_up() ? ST_DNS : ST_WIFI_DOWN, why);
    }
}

static void on_dns(const char *name, const ip_addr_t *ip, void *arg) {
    if (app.state != ST_DNS_WAIT) return;  // stale answer (WiFi dropped meanwhile)
    if (ip) {
        app.broker_ip = *ip;
        printf("broker %s -> %s\n", name, ipaddr_ntoa(ip));
        app.state = ST_MQTT_START;
    } else {
        retry_later(ST_DNS, "DNS lookup failed");
    }
}

// ---------------------------------------------------------------------------
// connection state machine
// ---------------------------------------------------------------------------
static void start_mqtt_connect(void) {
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
    ci.tls_config = app.tls;
#endif

    printf("MQTT connecting to %s:%d (tls=%d)\n", MQTT_SERVER_HOST, MQTT_SERVER_PORT, MQTT_TLS);
    err_t err = mqtt_client_connect(app.mqtt, &app.broker_ip, MQTT_SERVER_PORT, on_connection,
                                    NULL, &ci);
    if (err != ERR_OK) {
        retry_later(ST_DNS, "mqtt_client_connect failed");
        return;
    }
#if MQTT_TLS
    // Server Name Indication + hostname verification. Needed by most cloud
    // brokers (HiveMQ Cloud, AWS IoT, EMQX Cloud...). Must be set before the
    // TLS handshake starts, which happens later once TCP is connected.
    mbedtls_ssl_context *ssl = altcp_tls_context(app.mqtt->conn);
    if (ssl) mbedtls_ssl_set_hostname(ssl, MQTT_SERVER_HOST);
#endif
    app.state = ST_MQTT_CONNECTING;
}

static void network_step(void) {
    // Lost WiFi at any point -> start over.
    if (app.state >= ST_DNS && !wifi_link_up()) {
        printf("WiFi link lost\n");
        mqtt_disconnect(app.mqtt);  // also aborts a pending connect, no callback
        app.inflight = false;
        set_led(false);
        app.state = ST_WIFI_DOWN;
        app.retry_at = get_absolute_time();
    }

    switch (app.state) {
    case ST_WIFI_DOWN:
        if (!time_reached(app.retry_at)) break;
        printf("WiFi connecting to '%s'\n", WIFI_SSID);
        if (cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK)) {
            retry_later(ST_WIFI_DOWN, "WiFi connect call failed");
        } else {
            app.state = ST_WIFI_JOINING;
            app.retry_at = make_timeout_time_ms(30000);
        }
        break;

    case ST_WIFI_JOINING: {
        int st = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
        if (st == CYW43_LINK_UP) {
            printf("WiFi up, ip %s\n", ip4addr_ntoa(netif_ip4_addr(netif_list)));
            app.backoff_ms = BACKOFF_MIN_MS;
            if (!app.sntp_started) {
                sntp_setoperatingmode(SNTP_OPMODE_POLL);
                sntp_setservername(0, AQM_NTP_SERVER);
                sntp_init();
                app.sntp_started = true;
            }
            app.state = ST_DNS;
            app.retry_at = get_absolute_time();
        } else if (st == CYW43_LINK_FAIL || st == CYW43_LINK_NONET ||
                   st == CYW43_LINK_BADAUTH || time_reached(app.retry_at)) {
            char why[40];
            snprintf(why, sizeof(why), "WiFi join failed (%d)", st);
            cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
            retry_later(ST_WIFI_DOWN, why);
        }
        break;
    }

    case ST_DNS: {
        if (!time_reached(app.retry_at)) break;
        app.state = ST_DNS_WAIT;
        err_t err = dns_gethostbyname(MQTT_SERVER_HOST, &app.broker_ip, on_dns, NULL);
        if (err == ERR_OK) {
            start_mqtt_connect();  // cached or literal IP
        } else if (err != ERR_INPROGRESS) {
            retry_later(ST_DNS, "DNS request failed");
        }
        break;
    }

    case ST_MQTT_START:
        start_mqtt_connect();
        break;

    case ST_DNS_WAIT:
    case ST_MQTT_CONNECTING:
    case ST_MQTT_UP:
        break;
    }
}

// ---------------------------------------------------------------------------
// sampling + publishing
// ---------------------------------------------------------------------------
static void sample_step(void) {
    if (!time_reached(app.next_sample_at)) return;
    app.next_sample_at = make_timeout_time_ms(app.interval_s * 1000);

    aqm_sample_t s = {0};
    s.seq = app.seq++;
    s.uptime_ms = to_ms_since_boot(get_absolute_time());
    sensors_read_all(&s);
    queue_push(&s);

#if AQM_SERIAL_OUTPUT
    // Same JSON as MQTT, one line per sample, prefixed so a PC can pick it
    // out of the debug log (see bridge/serial_reader.py). Sent immediately,
    // independent of WiFi. If no PC is listening the output is just dropped.
    char json[96 + AQM_MAX_FIELDS * 40];
    if (payload_json(json, sizeof(json), AQM_DEVICE_ID, app.boot_id, &s) > 0) {
        printf(AQM_SERIAL_PREFIX "%s\n", json);
    }
#endif

    printf("sample %lu: %u fields | queued %u, dropped %u, sent %lu | state %d\n",
           (unsigned long)s.seq, s.n_fields, queue_count(), queue_dropped(),
           (unsigned long)app.published, app.state);
}

static void publish_step(void) {
    if (app.state != ST_MQTT_UP) return;

    if (app.inflight) {
        if (time_reached(app.inflight_deadline)) {
            printf("PUBACK timeout for seq %lu\n", (unsigned long)app.inflight_seq);
            app.inflight = false;  // resend (broker de-dupes nothing, the DB does)
        }
        return;
    }

    const aqm_sample_t *s = queue_peek();
    if (!s) return;

    char json[96 + AQM_MAX_FIELDS * 40];
    int len = payload_json(json, sizeof(json), AQM_DEVICE_ID, app.boot_id, s);
    if (len < 0) {
        printf("payload too large, dropping seq %lu\n", (unsigned long)s->seq);
        queue_pop();
        return;
    }

    err_t err = mqtt_publish(app.mqtt, TOPIC_TELEMETRY, json, (u16_t)len, 1, 0, on_publish_done,
                             NULL);
    if (err == ERR_OK) {
        app.inflight = true;
        app.inflight_seq = s->seq;
        app.inflight_deadline = make_timeout_time_ms(PUBACK_TIMEOUT_MS);
    }
    // ERR_MEM: output buffer full, simply try again next loop
}

// ---------------------------------------------------------------------------
int main(void) {
    stdio_init_all();
    sleep_ms(1500);  // give USB serial a moment so the first logs are visible
    printf("\n== air quality monitor %s ==\n", AQM_DEVICE_ID);

    if (cyw43_arch_init()) {
        printf("cyw43 init failed\n");
        return 1;
    }
    cyw43_arch_enable_sta_mode();

    snprintf(app.boot_id, sizeof(app.boot_id), "%08lx", (unsigned long)get_rand_32());
    app.interval_s = AQM_SAMPLE_INTERVAL_S;
    app.backoff_ms = BACKOFF_MIN_MS;
    app.state = ST_WIFI_DOWN;
    app.retry_at = get_absolute_time();
    app.next_sample_at = make_timeout_time_ms(5000);  // first sample shortly after boot

    sensors_init();

    app.mqtt = mqtt_client_new();
    if (!app.mqtt) {
        printf("mqtt_client_new failed\n");
        return 1;
    }
    mqtt_set_inpub_callback(app.mqtt, on_incoming_publish, on_incoming_data, NULL);

#if MQTT_TLS
#if defined(CRYPTO_CA) && defined(CRYPTO_KEY) && defined(CRYPTO_CERT)
    // mutual TLS (e.g. AWS IoT)
    app.tls = altcp_tls_create_config_client_2wayauth(
        (const u8_t *)CRYPTO_CA, sizeof(CRYPTO_CA),
        (const u8_t *)CRYPTO_KEY, sizeof(CRYPTO_KEY), (const u8_t *)"", 0,
        (const u8_t *)CRYPTO_CERT, sizeof(CRYPTO_CERT));
#elif defined(CRYPTO_CA)
    // server-auth TLS only (e.g. HiveMQ Cloud with username/password)
    app.tls = altcp_tls_create_config_client((const u8_t *)CRYPTO_CA, sizeof(CRYPTO_CA));
#else
#error "MQTT_TLS=1 needs at least CRYPTO_CA in crypto_consts.h"
#endif
    if (!app.tls) {
        printf("TLS config failed\n");
        return 1;
    }
#endif

    if (AQM_WATCHDOG_MS) watchdog_enable(AQM_WATCHDOG_MS, true);

    while (true) {
        cyw43_arch_poll();
        cyw43_arch_lwip_begin();
        network_step();
        sample_step();
        publish_step();
        cyw43_arch_lwip_end();
        if (AQM_WATCHDOG_MS) watchdog_update();
        cyw43_arch_wait_for_work_until(make_timeout_time_ms(50));
    }
}
