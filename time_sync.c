#include <stdio.h>

#include "pico/stdlib.h"

#include "time_sync.h"

static int64_t boot_epoch_ms;  // unix ms at uptime 0
static bool synced;

void aqm_sntp_set_time(uint32_t unix_seconds) {
    uint64_t now_ms = to_ms_since_boot(get_absolute_time());
    boot_epoch_ms = (int64_t)unix_seconds * 1000 - (int64_t)now_ms;
    if (!synced) printf("NTP time synced: %lu\n", (unsigned long)unix_seconds);
    synced = true;
}

bool time_is_synced(void) { return synced; }

uint64_t time_uptime_to_unix_ms(uint64_t uptime_ms) {
    return (uint64_t)(boot_epoch_ms + (int64_t)uptime_ms);
}
