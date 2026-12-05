#pragma once
/*
 * telemetry: builds one contract A report:
 *   {"v":1,"id":"node-A1B2C3","ble_count":17,"sensors":{"temp_c":21.4}}
 * Size limit CONTRACT_A_MAX_LEN is enforced here and only here. Knows nothing
 * about the gateway format.
 */
#include <stddef.h>

/* Returns bytes written (excluding NUL), or 0 if buf is too small. */
size_t telemetry_build_report(char *buf, size_t len);
