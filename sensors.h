#ifndef AQM_SENSORS_H_
#define AQM_SENSORS_H_

#include <stdbool.h>

#include "sample.h"

// ---------------------------------------------------------------------------
// Sensor driver interface.
//
// Every physical sensor gets one driver (see drivers/). A driver:
//   - init(): set up pins / bus, return false if the sensor is not present
//   - read(): add one or more values to the sample with aqm_sample_add()
//
// Use unit-suffixed keys so the data is self-describing in the database:
//   temp_c, rh_pct, pressure_hpa, co2_ppm, tvoc_ppb, pm1_0_ugm3,
//   pm2_5_ugm3, pm10_ugm3, nox_index, voc_index ...
//
// To add a sensor: copy drivers/template_i2c.c.example, implement it, add it
// to CMakeLists.txt and register it in the table in sensors.c.
// ---------------------------------------------------------------------------

typedef struct {
    const char *name;
    bool (*init)(void);
    bool (*read)(aqm_sample_t *sample);
} aqm_sensor_t;

// Initialise all registered sensors. Sensors whose init fails are skipped
// (and retried every few minutes).
void sensors_init(void);

// Read all working sensors into `sample`.
void sensors_read_all(aqm_sample_t *sample);

#endif
