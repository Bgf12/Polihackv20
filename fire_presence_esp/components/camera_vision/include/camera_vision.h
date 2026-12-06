#pragma once
/*
 * camera_vision: room person counter (R12-R17, v5). Owns the camera and the
 * esp-dl YOLO11n model; its task runs on core 1 and its inference also uses
 * idle time on core 0. The count leaves this component; image data leaves
 * it only through camera_vision_capture_jpeg() (R20: one picture on an
 * explicit request). Nothing is stored or logged.
 */
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Where vision is right now; shown in the serial JSON when unhealthy. */
typedef enum {
    VISION_ST_DISABLED,       /* VISION_ENABLED 0 */
    VISION_ST_NO_PSRAM,
    VISION_ST_CAMERA_FAILED,
    VISION_ST_WAIT_START,     /* camera ok, task not started yet (boot) */
    VISION_ST_LOADING_MODEL,
    VISION_ST_MODEL_FAILED,   /* see detail */
    VISION_ST_WARMING_UP,
    VISION_ST_CAPTURING,
    VISION_ST_INFERRING,
    VISION_ST_IDLE,           /* between pictures */
} vision_state_t;

typedef struct {
    bool           healthy;      /* false: omit vision data everywhere (R17) */
    uint32_t       occupancy;    /* persons in the latest picture */
    uint32_t       inference_ms; /* latest picture, preprocess + model + postprocess */
    uint32_t       frames;       /* pictures analysed since boot */
    uint32_t       age_ms;       /* since the latest successful result */
    vision_state_t state;
    uint32_t       state_ms;     /* time in the current state (a stuck stage keeps growing) */
    const char    *detail;       /* static string: failure reason or "" */
} vision_snapshot_t;

/* Checks PSRAM and inits the camera. The model loads later on the vision
 * task so boot is not delayed. An error means vision stays off; the node
 * keeps running. Never abort on it. */
esp_err_t   camera_vision_init(void);
esp_err_t   camera_vision_start(void);
/* Copy of the latest state; takes a spinlock for a few microseconds. */
void        camera_vision_get_snapshot(vision_snapshot_t *out);
const char *camera_vision_state_name(vision_state_t st);

/* R20: take ONE fresh picture now and JPEG-encode it. The vision task does
 * it (it is the only camera user), right away when idle, otherwise as soon
 * as the running inference ends. Blocks up to timeout_ms; one request at a
 * time. On ESP_OK *jpg is a heap buffer (PSRAM) the caller must free().
 * ESP_ERR_INVALID_STATE: no camera (or it was stopped); ESP_ERR_TIMEOUT. */
esp_err_t   camera_vision_capture_jpeg(uint32_t timeout_ms, uint8_t **jpg, size_t *len);
