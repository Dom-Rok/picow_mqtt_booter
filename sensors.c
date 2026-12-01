#include <math.h>
#include <stdio.h>

#include "pico/stdlib.h"

#include "sensors.h"

// ---------------------------------------------------------------------------
// Sensor registry — add your drivers here.
// ---------------------------------------------------------------------------
extern const aqm_sensor_t sensor_onboard_temp;
#ifdef AQM_FAKE_SENSORS
extern const aqm_sensor_t sensor_fake;
#endif
// extern const aqm_sensor_t sensor_my_i2c;   // <- e.g. from template_i2c.c

static const aqm_sensor_t *const SENSORS[] = {
    &sensor_onboard_temp,
#ifdef AQM_FAKE_SENSORS
    &sensor_fake,
#endif
    // &sensor_my_i2c,
};

#define N_SENSORS (sizeof(SENSORS) / sizeof(SENSORS[0]))
#define INIT_RETRY_MS (5 * 60 * 1000)

static bool sensor_ok[N_SENSORS];
static absolute_time_t next_init_retry;

bool aqm_sample_add(aqm_sample_t *s, const char *key, float value) {
    if (isnan(value) || isinf(value)) return false;
    if (s->n_fields >= AQM_MAX_FIELDS) {
        printf("sample full, dropping %s\n", key);
        return false;
    }
    s->fields[s->n_fields].key = key;
    s->fields[s->n_fields].value = value;
    s->n_fields++;
    return true;
}

static void try_init_missing(void) {
    for (unsigned i = 0; i < N_SENSORS; i++) {
        if (sensor_ok[i]) continue;
        sensor_ok[i] = SENSORS[i]->init();
        printf("sensor %-16s %s\n", SENSORS[i]->name, sensor_ok[i] ? "ok" : "NOT FOUND");
    }
    next_init_retry = make_timeout_time_ms(INIT_RETRY_MS);
}

void sensors_init(void) {
    try_init_missing();
}

void sensors_read_all(aqm_sample_t *sample) {
    if (absolute_time_diff_us(get_absolute_time(), next_init_retry) <= 0) {
        try_init_missing();
    }
    for (unsigned i = 0; i < N_SENSORS; i++) {
        if (!sensor_ok[i]) continue;
        if (!SENSORS[i]->read(sample)) {
            printf("sensor %s read failed\n", SENSORS[i]->name);
            // a sensor failing repeatedly could be marked !ok here to re-init it
        }
    }
}
