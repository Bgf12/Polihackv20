#pragma once
/*
 * telemetry: builds one node report in the Room Gateway's room format
 * (v6: the same object goes node -> root -> gateway):
 *   {"v":1,"id":"node-A1B2C3","people_count":4,"ble_count":17,
 *    "sensors":{"temp_c":21.4,"hum_pct":40},"floor":1,
 *    "room_name":"node-A1B2C3","online":true}
 * people_count only while the camera is healthy (PEOPLE_COUNT_SOURCE);
 * floor only if REPORT_FLOOR_ENABLED; hazard never (see config.h).
 * Size limit CONTRACT_A_MAX_LEN is enforced here and only here; sensors are
 * dropped first, never the other keys.
 */
#include <stdbool.h>
#include <stddef.h>

/* Returns bytes written (excluding NUL), or 0 if buf is too small. */
size_t telemetry_build_report(char *buf, size_t len);

/* True when the latest sensor values (or the panic button) give a hazard
 * other than the one in the last report built: such a report should go out
 * now, not at the next period. An omitted hazard never counts as a change.
 * Cheap; safe to call from another task than telemetry_build_report. */
bool   telemetry_hazard_changed(void);
