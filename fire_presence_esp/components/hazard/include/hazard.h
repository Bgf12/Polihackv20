#pragma once
/*
 * hazard (R18): turns the latest sensor values into the gateway "hazard"
 * string, using the rules in config.h (HAZARD_RULES). Pure logic: no
 * ESP-IDF calls, host-testable. Not thread-safe: call from one task (report).
 */
#include <stddef.h>
#include "sensor.h"

/* values: the fresh values of healthy sensors (sensor_registry_get_latest).
 * Returns the first active rule's name (e.g. "FIRE"), HAZARD_SAFE_VALUE when
 * every enabled rule has a reading and none is active, or NULL when the key
 * must be omitted (hazards disabled, or a rule's sensor has no reading). */
const char *hazard_evaluate(const sensor_value_t *values, size_t n);
