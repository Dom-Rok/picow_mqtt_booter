// Uplink: HTTPS POST straight into Supabase (PostgREST).
//
//   POST https://<project>.supabase.co/rest/v1/readings?on_conflict=device_id,boot_id,seq
//   apikey: <publishable / anon key>         (public by design, insert-only via RLS)
//   x-device-token: <per-device secret>      (checked by an RLS policy, see schema.sql)
//   Prefer: resolution=ignore-duplicates,return=minimal
//   [ {row}, {row}, ... ]                    (up to AQM_UPLOAD_BATCH queued samples)
//
// One short-lived TLS connection per request ("Connection: close"): simple
// and robust against NAT / Cloudflare idle timeouts. Samples leave the queue
// only after a 2xx answer; re-sending a row is harmless (ignore-duplicates).

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "lwip/altcp.h"
#include "lwip/altcp_tls.h"
#include "lwip/dns.h"
#include "mbedtls/ssl.h"

#include "aqm_config.h"
#include "payload.h"
#include "sample_queue.h"
#include "secrets.h"
#include "supabase_ca.h"
#include "time_sync.h"
#include "uplink.h"

#if !defined(SUPABASE_HOST) || !defined(SUPABASE_KEY) || !defined(AQM_DEVICE_TOKEN)
#error "Set SUPABASE_HOST, SUPABASE_KEY and AQM_DEVICE_TOKEN in secrets.h"
#endif

#ifndef SUPABASE_TABLE
#define SUPABASE_TABLE "readings"
#endif

#define HTTPS_PORT 443
#define REQUEST_TIMEOUT_MS 30000
#define BACKOFF_MIN_MS 5000
#define BACKOFF_MAX_MS (5 * 60 * 1000)
#define HDR_ROOM 1024
#define BODY_MAX 8192
#define WRITE_CHUNK 1024  // must stay below MBEDTLS_SSL_OUT_CONTENT_LEN (2048)

typedef enum { IDLE, DNS_WAIT, CONNECTING, SENDING, WAIT_RESPONSE } phase_t;

static struct {
    phase_t phase;
    const char *boot_id;
    struct altcp_tls_config *tls;
    struct altcp_pcb *conn;
    ip_addr_t ip;

    absolute_time_t deadline;     // for the request in flight
    absolute_time_t next_try;     // backoff / upload interval
    uint32_t backoff_ms;
    unsigned max_batch;           // shrinks to 1 to isolate a rejected row

    char tx[HDR_ROOM + BODY_MAX];
    const char *tx_ptr;
    size_t tx_left;
    uint32_t batch_last_seq;
    unsigned batch_n;

    char rx[512];
    size_t rx_len;

    // set from lwIP callbacks, acted upon in uplink_step() so the connection
    // is never closed from inside its own callback
    bool remote_closed;
    err_t conn_error;   // ERR_OK = none

    bool healthy;
    uint32_t sent;
} up;

// ---------------------------------------------------------------------------
static void close_conn(void) {
    if (!up.conn) return;
    altcp_arg(up.conn, NULL);
    altcp_recv(up.conn, NULL);
    altcp_sent(up.conn, NULL);
    altcp_err(up.conn, NULL);
    if (altcp_close(up.conn) != ERR_OK) altcp_abort(up.conn);
    up.conn = NULL;
}

static void schedule_retry(const char *why) {
    close_conn();
    printf("supabase: %s, retry in %lu s\n", why, (unsigned long)(up.backoff_ms / 1000));
    up.next_try = make_timeout_time_ms(up.backoff_ms);
    up.backoff_ms = MIN(up.backoff_ms * 2, BACKOFF_MAX_MS);
    up.phase = IDLE;
    up.healthy = false;
}

static int response_status(void) {
    // "HTTP/1.1 201 Created"
    if (up.rx_len < 12 || memcmp(up.rx, "HTTP/1.", 7) != 0) return 0;
    int code = 0;
    for (int i = 9; i < 12; i++) code = code * 10 + (up.rx[i] - '0');
    return code;
}

static void finish_request(void) {
    int code = response_status();
    up.rx[up.rx_len] = 0;
    char *body = strstr(up.rx, "\r\n\r\n");
    body = body ? body + 4 : "";

    if (code >= 200 && code < 300) {
        queue_pop_through(up.batch_last_seq);
        up.sent += up.batch_n;
        up.backoff_ms = BACKOFF_MIN_MS;
        up.max_batch = AQM_UPLOAD_BATCH;
        up.healthy = true;
        printf("supabase: stored %u reading(s), %u queued\n", up.batch_n, queue_count());
        close_conn();
        up.phase = IDLE;
        up.next_try = make_timeout_time_ms(AQM_UPLOAD_INTERVAL_S * 1000);
        return;
    }

    printf("supabase: HTTP %d %s\n", code, body);
    if (code == 400 || code == 422) {
        // The data itself was rejected. Find the bad row by sending one at a
        // time; a single rejected row is dropped so it can't block the queue.
        if (up.batch_n == 1) {
            printf("supabase: dropping rejected reading seq %lu\n",
                   (unsigned long)up.batch_last_seq);
            queue_pop_through(up.batch_last_seq);
            up.backoff_ms = BACKOFF_MIN_MS;
        }
        up.max_batch = 1;
        schedule_retry("bad request");
    } else if (code == 401 || code == 403) {
        schedule_retry("rejected: check SUPABASE_KEY / AQM_DEVICE_TOKEN / device_tokens table");
    } else if (code == 404) {
        schedule_retry("table not found: did you run supabase/schema.sql?");
    } else {
        schedule_retry(code ? "server error" : "no valid HTTP response");
    }
}

// ---------------------------------------------------------------------------
// lwIP callbacks
// ---------------------------------------------------------------------------
static void pump_tx(void) {
    while (up.conn && up.tx_left) {
        // write what fits now; the rest continues from the sent callback
        u16_t n = (u16_t)MIN(MIN(up.tx_left, WRITE_CHUNK), altcp_sndbuf(up.conn));
        if (n < MIN(up.tx_left, 128)) break;  // avoid lots of tiny TLS records
        err_t err = altcp_write(up.conn, up.tx_ptr, n, TCP_WRITE_FLAG_COPY);
        if (err == ERR_MEM) break;  // try again from the sent callback
        if (err != ERR_OK) {
            up.conn_error = err;
            return;
        }
        up.tx_ptr += n;
        up.tx_left -= n;
    }
    if (up.conn) altcp_output(up.conn);
    if (up.conn && !up.tx_left && up.phase == SENDING) up.phase = WAIT_RESPONSE;
}

static err_t on_sent(void *arg, struct altcp_pcb *conn, u16_t len) {
    pump_tx();
    return ERR_OK;
}

static err_t on_recv(void *arg, struct altcp_pcb *conn, struct pbuf *p, err_t err) {
    if (!p) {  // server closed the connection: response complete
        up.remote_closed = true;
        return ERR_OK;
    }
    size_t room = sizeof(up.rx) - 1 - up.rx_len;
    up.rx_len += pbuf_copy_partial(p, up.rx + up.rx_len, (u16_t)MIN(room, p->tot_len), 0);
    up.rx[up.rx_len] = 0;
    altcp_recved(conn, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    up.conn = NULL;  // already freed by lwIP
    up.conn_error = err != ERR_OK ? err : ERR_ABRT;
}

static err_t on_connected(void *arg, struct altcp_pcb *conn, err_t err) {
    // for altcp_tls this fires after the TLS handshake completed
    if (err != ERR_OK) {
        up.conn_error = err;
        return ERR_OK;
    }
    up.phase = SENDING;
    pump_tx();
    return ERR_OK;
}

static void start_connect(void) {
    up.conn = altcp_tls_new(up.tls, IPADDR_TYPE_V4);
    if (!up.conn) {
        schedule_retry("out of memory for TLS connection");
        return;
    }
    // SNI (Cloudflare requires it) + hostname check against the certificate
    mbedtls_ssl_set_hostname(altcp_tls_context(up.conn), SUPABASE_HOST);
    altcp_arg(up.conn, NULL);
    altcp_recv(up.conn, on_recv);
    altcp_sent(up.conn, on_sent);
    altcp_err(up.conn, on_err);
    up.phase = CONNECTING;
    up.remote_closed = false;
    up.conn_error = ERR_OK;
    if (altcp_connect(up.conn, &up.ip, HTTPS_PORT, on_connected) != ERR_OK) {
        schedule_retry("connect call failed");
    }
}

static void on_dns(const char *name, const ip_addr_t *ip, void *arg) {
    if (up.phase != DNS_WAIT) return;
    if (!ip) {
        schedule_retry("DNS lookup failed");
        return;
    }
    up.ip = *ip;
    start_connect();
}

// ---------------------------------------------------------------------------
// request building
// ---------------------------------------------------------------------------
static bool build_request(void) {
    char *body = up.tx + HDR_ROOM;
    size_t pos = 0;
    up.batch_n = 0;

    body[pos++] = '[';
    const aqm_sample_t *s;
    while (up.batch_n < up.max_batch && (s = queue_at(up.batch_n)) != NULL) {
        // leave room for ',' and ']'
        int n = payload_supabase_row(body + pos + (up.batch_n ? 1 : 0),
                                     BODY_MAX - pos - 2, AQM_DEVICE_ID, up.boot_id, s);
        if (n < 0) {
            if (up.batch_n == 0) {
                printf("supabase: reading seq %lu too large, dropping\n", (unsigned long)s->seq);
                queue_pop();
                return false;
            }
            break;  // body full, send what we have
        }
        if (up.batch_n) body[pos++] = ',';
        pos += n;
        up.batch_last_seq = s->seq;
        up.batch_n++;
    }
    body[pos++] = ']';
    if (!up.batch_n) return false;

    // Legacy anon keys are JWTs and also go in Authorization; the newer
    // sb_publishable_... keys must only be sent as `apikey`.
    const char *key = SUPABASE_KEY;
    bool jwt = strncmp(key, "eyJ", 3) == 0;

    char hdr[HDR_ROOM];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "POST /rest/v1/" SUPABASE_TABLE "?on_conflict=device_id,boot_id,seq HTTP/1.1\r\n"
                        "Host: " SUPABASE_HOST "\r\n"
                        "apikey: %s\r\n"
                        "%s%s%s"
                        "x-device-token: " AQM_DEVICE_TOKEN "\r\n"
                        "Content-Type: application/json\r\n"
                        "Prefer: resolution=ignore-duplicates,return=minimal\r\n"
                        "Content-Length: %u\r\n"
                        "Connection: close\r\n"
                        "\r\n",
                        key, jwt ? "Authorization: Bearer " : "", jwt ? key : "", jwt ? "\r\n" : "",
                        (unsigned)pos);
    if (hlen < 0 || hlen >= HDR_ROOM) {
        printf("supabase: request header too long (key too long?)\n");
        return false;
    }
    // put the header directly in front of the body -> one contiguous buffer
    memcpy(body - hlen, hdr, hlen);
    up.tx_ptr = body - hlen;
    up.tx_left = hlen + pos;
    up.rx_len = 0;
    up.rx[0] = 0;
    return true;
}

// ---------------------------------------------------------------------------
// public interface
// ---------------------------------------------------------------------------
void uplink_init(const char *boot_id) {
    up.boot_id = boot_id;
    up.backoff_ms = BACKOFF_MIN_MS;
    up.max_batch = AQM_UPLOAD_BATCH;
    up.next_try = get_absolute_time();
    static const char ca[] = SUPABASE_CA_BUNDLE;
    up.tls = altcp_tls_create_config_client((const u8_t *)ca, sizeof(ca));
    if (!up.tls) printf("supabase: TLS config failed (CA bundle)\n");
    printf("uplink: Supabase https://%s/rest/v1/%s\n", SUPABASE_HOST, SUPABASE_TABLE);
}

void uplink_step(bool wifi_up) {
    if (!wifi_up) {
        if (up.phase != IDLE) {
            close_conn();
            up.phase = IDLE;
        }
        up.healthy = false;
        return;
    }

    if (up.phase != IDLE) {
        if (up.phase >= SENDING) {
            int code = response_status();
            // Success answers have an empty body (return=minimal): done as
            // soon as the headers are in. Errors: wait for the body + close.
            bool headers_done = strstr(up.rx, "\r\n\r\n") != NULL;
            if (up.remote_closed || (code >= 200 && code < 300 && headers_done)) {
                finish_request();
                return;
            }
        }
        if (up.conn_error != ERR_OK) {
            char why[40];
            snprintf(why, sizeof(why), "connection error %d", up.conn_error);
            schedule_retry(why);
        } else if (time_reached(up.deadline)) {
            schedule_retry("request timed out");
        }
        return;
    }

    // IDLE: anything to send?
    if (!up.tls || !queue_count() || !time_reached(up.next_try)) return;
    if (!time_is_synced()) return;  // rows need a real timestamp; NTP takes a few s
    if (!build_request()) return;

    up.deadline = make_timeout_time_ms(REQUEST_TIMEOUT_MS);
    up.phase = DNS_WAIT;
    err_t err = dns_gethostbyname(SUPABASE_HOST, &up.ip, on_dns, NULL);
    if (err == ERR_OK) {
        start_connect();
    } else if (err != ERR_INPROGRESS) {
        schedule_retry("DNS request failed");
    }
}

bool uplink_handshaking(void) { return up.phase == CONNECTING; }
bool uplink_healthy(void) { return up.healthy; }
uint32_t uplink_sent_count(void) { return up.sent; }
const char *uplink_name(void) { return "supabase"; }
