// Air-quality monitor firmware for the Raspberry Pi Pico W.
//
//   sensors --(every N s)--> RAM queue --uplink--> Supabase (default) or MQTT
//                               \--> USB serial ("AQM {json}" lines)
//
// Readings stay in the queue until the server confirmed it stored them, so
// WiFi / internet outages don't lose data (up to AQM_QUEUE_LEN samples).
// This file owns WiFi, NTP, sampling, serial output and the watchdog; the
// uplink (uplink_supabase.c / uplink_mqtt.c) owns the server connection.

#include <stdio.h>

#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "pico/stdlib.h"

#include "lwip/apps/sntp.h"

#include "aqm_config.h"
#include "payload.h"
#include "sample_queue.h"
#include "sensors.h"
#include "time_sync.h"
#include "uplink.h"

#ifndef AQM_WATCHDOG_MS
#define AQM_WATCHDOG_MS 8000  // 0 disables; reboots the board if the loop hangs
#endif

#define WIFI_JOIN_TIMEOUT_MS 30000
#define WIFI_BACKOFF_MIN_MS 2000
#define WIFI_BACKOFF_MAX_MS 60000

typedef enum { WIFI_DOWN, WIFI_JOINING, WIFI_UP } wifi_state_t;

static struct {
    wifi_state_t wifi;
    absolute_time_t wifi_retry_at;
    uint32_t wifi_backoff_ms;
    bool sntp_started;

    uint32_t interval_s;
    uint32_t seq;
    absolute_time_t next_sample_at;
    char boot_id[9];

    bool watchdog_on;
    bool led;
} app;

void aqm_set_interval(uint32_t seconds) {
    if (seconds < 5 || seconds > 3600) {
        printf("ignoring interval %lu s (allowed 5..3600)\n", (unsigned long)seconds);
        return;
    }
    app.interval_s = seconds;
    app.next_sample_at = make_timeout_time_ms(seconds * 1000);
    printf("sample interval set to %lu s\n", (unsigned long)seconds);
}

// ---------------------------------------------------------------------------
// WiFi
// ---------------------------------------------------------------------------
static void wifi_retry_later(const char *why) {
    printf("%s, retrying in %lu ms\n", why, (unsigned long)app.wifi_backoff_ms);
    app.wifi = WIFI_DOWN;
    app.wifi_retry_at = make_timeout_time_ms(app.wifi_backoff_ms);
    app.wifi_backoff_ms = MIN(app.wifi_backoff_ms * 2, WIFI_BACKOFF_MAX_MS);
}

static void wifi_step(void) {
    int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);

    switch (app.wifi) {
    case WIFI_DOWN:
        if (!time_reached(app.wifi_retry_at)) break;
        printf("WiFi connecting to '%s'\n", WIFI_SSID);
        if (cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK)) {
            wifi_retry_later("WiFi connect call failed");
        } else {
            app.wifi = WIFI_JOINING;
            app.wifi_retry_at = make_timeout_time_ms(WIFI_JOIN_TIMEOUT_MS);
        }
        break;

    case WIFI_JOINING:
        if (link == CYW43_LINK_UP) {
            printf("WiFi up, ip %s\n", ip4addr_ntoa(netif_ip4_addr(netif_list)));
            app.wifi = WIFI_UP;
            app.wifi_backoff_ms = WIFI_BACKOFF_MIN_MS;
            if (!app.sntp_started) {
                sntp_setoperatingmode(SNTP_OPMODE_POLL);
                sntp_setservername(0, AQM_NTP_SERVER);
                sntp_init();
                app.sntp_started = true;
            }
        } else if (link == CYW43_LINK_FAIL || link == CYW43_LINK_NONET ||
                   link == CYW43_LINK_BADAUTH || time_reached(app.wifi_retry_at)) {
            char why[40];
            snprintf(why, sizeof(why), "WiFi join failed (%d)", link);
            cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
            wifi_retry_later(why);
        }
        break;

    case WIFI_UP:
        if (link != CYW43_LINK_UP) {
            printf("WiFi link lost\n");
            app.wifi = WIFI_DOWN;
            app.wifi_retry_at = get_absolute_time();
        }
        break;
    }
}

// ---------------------------------------------------------------------------
// sampling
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
    // One line per sample, prefixed so a PC can pick it out of the debug log
    // (see bridge/serial_reader.py). Independent of WiFi; dropped if no PC
    // is listening.
    char json[96 + AQM_MAX_FIELDS * 40];
    if (payload_json(json, sizeof(json), AQM_DEVICE_ID, app.boot_id, &s) > 0) {
        printf(AQM_SERIAL_PREFIX "%s\n", json);
    }
#endif

    printf("sample %lu: %u fields | queued %u, dropped %u, uploaded %lu | wifi %d %s %s\n",
           (unsigned long)s.seq, s.n_fields, queue_count(), queue_dropped(),
           (unsigned long)uplink_sent_count(), app.wifi, uplink_name(),
           uplink_healthy() ? "ok" : "-");
}

// The TLS handshake can keep the CPU busy for several seconds inside one
// lwIP callback, so the watchdog is paused just for that phase.
static void watchdog_step(void) {
    if (!AQM_WATCHDOG_MS) return;
    bool want = !uplink_handshaking();
    if (want && !app.watchdog_on) watchdog_enable(AQM_WATCHDOG_MS, true);
    if (!want && app.watchdog_on) watchdog_disable();
    app.watchdog_on = want;
    if (want) watchdog_update();
}

// ---------------------------------------------------------------------------
int main(void) {
    stdio_init_all();
    sleep_ms(1500);  // give USB serial a moment so the first logs are visible
    printf("\n== air quality monitor %s ==\n", AQM_DEVICE_ID);
    if (watchdog_caused_reboot()) printf("(restarted by watchdog)\n");

    if (cyw43_arch_init()) {
        printf("cyw43 init failed\n");
        return 1;
    }
    cyw43_arch_enable_sta_mode();

    snprintf(app.boot_id, sizeof(app.boot_id), "%08lx", (unsigned long)get_rand_32());
    app.interval_s = AQM_SAMPLE_INTERVAL_S;
    app.wifi_backoff_ms = WIFI_BACKOFF_MIN_MS;
    app.wifi = WIFI_DOWN;
    app.wifi_retry_at = get_absolute_time();
    app.next_sample_at = make_timeout_time_ms(5000);  // first sample shortly after boot

    sensors_init();
    uplink_init(app.boot_id);

    while (true) {
        cyw43_arch_poll();
        cyw43_arch_lwip_begin();
        wifi_step();
        sample_step();
        uplink_step(app.wifi == WIFI_UP);
        cyw43_arch_lwip_end();
        bool led = app.wifi == WIFI_UP && uplink_healthy();  // LED on = data is reaching the server
        if (led != app.led) cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, app.led = led);
        watchdog_step();
        cyw43_arch_wait_for_work_until(make_timeout_time_ms(50));
    }
}
