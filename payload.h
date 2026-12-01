#ifndef AQM_PAYLOAD_H_
#define AQM_PAYLOAD_H_

#include <stddef.h>

#include "sample.h"

// Serialise a sample to JSON:
// {"device":"aqm-01","boot":"1a2b3c4d","seq":42,"ts":1764590000123,
//  "uptime_ms":1260000,"data":{"chip_temp_c":27.31,"co2_ppm":612.00}}
// "ts" (unix ms) is null until the device has synced with NTP.
// Returns length written, or -1 if the buffer was too small.
int payload_json(char *buf, size_t len, const char *device_id, const char *boot_id,
                 const aqm_sample_t *s);

// Serialise a sample as one row of the Supabase `readings` table:
// {"device_id":"aqm-01","boot_id":"1a2b3c4d","seq":42,
//  "measured_at":"2026-12-01T13:12:07.481Z","data":{...}}
// Needs synced time. Returns length written, or -1 if it didn't fit.
int payload_supabase_row(char *buf, size_t len, const char *device_id, const char *boot_id,
                         const aqm_sample_t *s);

#endif
