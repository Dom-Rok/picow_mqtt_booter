#ifndef AQM_SAMPLE_H_
#define AQM_SAMPLE_H_

#include <stdbool.h>
#include <stdint.h>

#include "aqm_config.h"

// One field of a reading, e.g. { "co2_ppm", 612.0 }.
// `key` must point to a string literal / static storage (it is not copied).
typedef struct {
    const char *key;
    float value;
} aqm_field_t;

// One measurement cycle: every sensor read once at the same moment.
typedef struct {
    uint32_t seq;          // increments per sample since boot
    uint64_t uptime_ms;    // when it was taken (ms since boot)
    uint8_t n_fields;
    aqm_field_t fields[AQM_MAX_FIELDS];
} aqm_sample_t;

// Add a value to a sample. Returns false if the sample is full or value is NaN.
bool aqm_sample_add(aqm_sample_t *s, const char *key, float value);

#endif
