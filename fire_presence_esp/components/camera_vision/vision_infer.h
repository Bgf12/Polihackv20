#pragma once
/* Private to camera_vision: C interface to the C++ Edge Impulse wrapper. */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "centroid_tracker.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP_ERR_NOT_FOUND when no model is compiled in. */
esp_err_t   vision_infer_init(void);
/* gray: VISION_IMG_W x VISION_IMG_H bytes (downscaled to the model input
 * inside). Writes centroids above the
 * confidence threshold in VISION_IMG_W x VISION_IMG_H pixel coordinates. */
esp_err_t   vision_infer_run(const uint8_t *gray, ct_point_t *out, size_t max,
                             size_t *n, uint32_t *infer_ms);
const char *vision_infer_model_name(void);

#ifdef __cplusplus
}
#endif
