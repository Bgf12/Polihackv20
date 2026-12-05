#pragma once
/*
 * debug_http: bring-up only. GET /capture returns one JPEG from the camera,
 * taken at request time (no stream). Compiled in but inactive unless
 * DEBUG_CAPTURE_HTTP_ENABLED is 1. Breaks the privacy non-goal while on.
 */
#include "esp_err.h"

esp_err_t debug_http_start(void);
