// Fake air-quality sensor that produces plausible values.
// Enabled with -DAQM_FAKE_SENSORS=1 so the whole MQTT -> database pipeline
// can be tested before real hardware arrives.

#include <math.h>

#include "pico/rand.h"
#include "pico/stdlib.h"

#include "sensors.h"

static float jitter(float span) {
    return ((get_rand_32() % 1000) / 1000.0f - 0.5f) * span;
}

static bool init(void) { return true; }

static bool read(aqm_sample_t *s) {
    float t = to_ms_since_boot(get_absolute_time()) / 1000.0f;
    float wave = sinf(t / 600.0f);  // slow 1-hour-ish cycle
    aqm_sample_add(s, "temp_c", 21.5f + 1.5f * wave + jitter(0.2f));
    aqm_sample_add(s, "rh_pct", 45.0f - 5.0f * wave + jitter(1.0f));
    aqm_sample_add(s, "co2_ppm", 650.0f + 250.0f * wave + jitter(20.0f));
    aqm_sample_add(s, "pm2_5_ugm3", 8.0f + 4.0f * wave + jitter(1.0f));
    aqm_sample_add(s, "pm10_ugm3", 14.0f + 6.0f * wave + jitter(2.0f));
    return true;
}

const aqm_sensor_t sensor_fake = {
    .name = "fake",
    .init = init,
    .read = read,
};
