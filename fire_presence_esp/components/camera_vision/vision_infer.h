#pragma once
/* Private to camera_vision: C interface to the C++ model wrappers. */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct { float x, y; } vision_point_t;   /* detection centre */

#ifdef __cplusplus
extern "C" {
#endif

/* ESP_ERR_NOT_FOUND when no model is compiled in. */
esp_err_t   vision_infer_init(void);
/* img: one camera frame in the backend's capture format (see vision_model.h),
 * w x h pixels. Writes centroids above the confidence threshold in
 * VISION_IMG_W x VISION_IMG_H coordinates. */
esp_err_t   vision_infer_run(const uint8_t *img, int w, int h, vision_point_t *out, size_t max,
                             size_t *n, uint32_t *infer_ms);
const char *vision_infer_model_name(void);

#ifdef __cplusplus
}
#endif
