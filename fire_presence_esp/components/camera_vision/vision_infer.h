#pragma once
/* Private to camera_vision: C interface to the C++ esp-dl YOLO11n wrapper. */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the model (activation arena in PSRAM, weights stay in flash).
 * ESP_ERR_NO_MEM if PSRAM is too small; never aborts on that. */
esp_err_t   vision_infer_init(void);
/* rgb565: w x h camera frame. Counts COCO persons at or above
 * VISION_MIN_CONFIDENCE. The frame may be returned to the driver after this. */
esp_err_t   vision_infer_run(const uint8_t *rgb565, int w, int h, uint32_t *people,
                             uint32_t *infer_ms);
const char *vision_infer_model_name(void);
/* Static short reason for the last init failure ("" if none). */
const char *vision_infer_last_error(void);

#ifdef __cplusplus
}
#endif
