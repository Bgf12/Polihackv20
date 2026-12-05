#pragma once
/*
 * capture_http (R20): GET <CAPTURE_HTTP_PATH> on the node's LAN IP returns
 * one fresh JPEG picture to the computer that asked. No video, no other
 * pictures, nothing stored. Only the mesh root has a LAN IP.
 */
#include "esp_err.h"

/* Start the server once (idempotent). Called when the root gets its IP. */
esp_err_t capture_http_start(void);
