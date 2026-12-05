#pragma once
/*
 * capture_relay (R20): one picture from another node over the mesh.
 *   root -> node : REQ
 *   node -> root : DATA chunks (in order), or ERR
 * Binary messages start with CAPTURE_RELAY_MAGIC, never '{', so main.c can
 * tell them from JSON reports. Nothing is stored: the node frees the JPEG
 * after the last chunk, the root after the HTTP reply.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CAPTURE_RELAY_MAGIC 0xCA

bool capture_relay_is_msg(const uint8_t *data, size_t len);

/* Root, any task: ask node `mac` for a picture and wait for it. On ESP_OK
 * *jpg is a PSRAM buffer the caller must free(). ESP_ERR_TIMEOUT: no
 * (complete) answer; ESP_ERR_INVALID_STATE: busy or not root; other codes
 * come from the node (e.g. its camera is missing). */
esp_err_t capture_relay_fetch(const uint8_t mac[6], uint32_t timeout_ms, uint8_t **jpg, size_t *len);

/* mesh_rx callbacks (short, non-blocking). */
void capture_relay_on_root_rx(const uint8_t from[6], const uint8_t *data, size_t len);
void capture_relay_on_node_rx(const uint8_t from[6], const uint8_t *data, size_t len);
