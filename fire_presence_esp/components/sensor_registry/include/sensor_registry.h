#pragma once
/*
 * sensor_registry: holds the enabled drivers and their latest healthy values.
 * sample_all() runs on the sensor task; get_latest() is safe from any task
 * and never waits for a sensor read.
 */
#include <stddef.h>
#include "esp_err.h"
#include "sensor.h"

/* Calls drv->init(); a sensor whose init fails stays registered but unhealthy. */
esp_err_t sensor_registry_register(const sensor_driver_t *drv);
/* Read every sensor whose interval elapsed. Call periodically from one task. */
void      sensor_registry_sample_all(void);
/* Copy fresh values of healthy sensors; returns how many were written. */
size_t    sensor_registry_get_latest(sensor_value_t *out, size_t max);
