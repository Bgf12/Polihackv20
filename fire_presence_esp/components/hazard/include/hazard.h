#pragma once
/*
 * hazard (R18): turns the latest sensor values into the gateway "hazard"
 * string, using the rules in config.h (HAZARD_RULES). Pure logic: no
 * ESP-IDF calls, host-testable. Not thread-safe: the caller serialises all
 * calls (telemetry holds a lock around both functions).
 */
#include <stddef.h>
#include "sensor.h"

/* values: the fresh values of healthy sensors (sensor_registry_get_latest).
 * Returns the first active rule's name (e.g. "FIRE"), HAZARD_SAFE_VALUE when
 * every enabled rule has a reading and none is active, or NULL when the key
 * must be omitted (hazards disabled, or a rule's sensor has no reading). */
const char *hazard_evaluate(const sensor_value_t *values, size_t n);

/* What hazard_evaluate would return for these values, without changing the
 * latched state: used to notice a hazard change between reports. */
const char *hazard_preview(const sensor_value_t *values, size_t n);
