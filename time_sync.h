#ifndef AQM_TIME_SYNC_H_
#define AQM_TIME_SYNC_H_

#include <stdbool.h>
#include <stdint.h>

// Called by lwIP's SNTP client (see SNTP_SET_SYSTEM_TIME in lwipopts.h).
void aqm_sntp_set_time(uint32_t unix_seconds);

bool time_is_synced(void);

// Convert a boot-relative timestamp to unix milliseconds. Works for samples
// taken *before* the first NTP sync too, as long as the device hasn't rebooted.
uint64_t time_uptime_to_unix_ms(uint64_t uptime_ms);

#endif
