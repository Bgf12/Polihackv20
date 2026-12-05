#pragma once
/*
 * camera_vision: overhead doorway counter (R12-R17). Owns the camera, the
 * Edge Impulse call and the tracker; runs on core 1. Only counters leave
 * this component: no image data is stored, logged or sent.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool     healthy;       /* false: omit vision data everywhere (R17) */
    uint32_t people;        /* people detected in the latest frame */
    float    fps;
    uint32_t inference_ms;
    uint32_t frames;
} vision_snapshot_t;

/* Checks PSRAM, inits camera and model. An error means vision stays off;
 * the node keeps running. Never abort on it. */
esp_err_t camera_vision_init(void);
esp_err_t camera_vision_start(void);
/* Copy of the latest state; takes a spinlock for a few microseconds. */
void      camera_vision_get_snapshot(vision_snapshot_t *out);

/* DEBUG ONLY (DEBUG_CAPTURE_HTTP_ENABLED): JPEG of the next camera frame,
 * encoded by the vision task. Blocks the caller up to timeout_ms. On ESP_OK
 * the caller owns *jpg and must free() it. Never called by normal firmware. */
esp_err_t camera_vision_capture_jpeg(uint8_t **jpg, size_t *len, uint32_t timeout_ms);
