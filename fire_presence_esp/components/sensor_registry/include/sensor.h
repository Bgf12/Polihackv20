#pragma once
/*
 * Common sensor driver interface (R7). A driver fills named values; keys
 * carry their unit (temp_c, hum_pct, pressure_hpa, ...) and are never renamed.
 * A driver never invents a value: on failure it returns an error.
 */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define SENSOR_MAX_VALUES 4   /* values one driver may report */

typedef struct {
    const char *key;    /* static string, e.g. "temp_c" */
    float       value;
} sensor_value_t;

typedef struct {
    const char *name;                 /* for logs */
    uint32_t    interval_ms;          /* own sample interval */
    esp_err_t (*init)(void);          /* may be NULL */
    /* Fill out[0..max-1], set *n. Return ESP_OK only for a real reading. */
    esp_err_t (*read)(sensor_value_t *out, size_t max, size_t *n);
} sensor_driver_t;
