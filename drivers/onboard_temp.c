// RP2040 internal temperature sensor (ADC input 4).
// Always present, so it doubles as a "the pipeline works" signal before any
// external sensors are wired up. It measures the chip, not the room — expect
// a few degrees above ambient.

#include "hardware/adc.h"

#include "sensors.h"

static bool init(void) {
    adc_init();
    adc_set_temp_sensor_enabled(true);
    return true;
}

static bool read(aqm_sample_t *s) {
    adc_select_input(4);
    // average a few conversions to reduce noise
    uint32_t acc = 0;
    for (int i = 0; i < 16; i++) acc += adc_read();
    float volts = (acc / 16.0f) * 3.3f / (1 << 12);
    float temp_c = 27.0f - (volts - 0.706f) / 0.001721f;
    return aqm_sample_add(s, "chip_temp_c", temp_c);
}

const aqm_sensor_t sensor_onboard_temp = {
    .name = "onboard_temp",
    .init = init,
    .read = read,
};
