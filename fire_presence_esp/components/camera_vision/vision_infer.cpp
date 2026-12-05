/* The only C++ in the firmware: wraps the Edge Impulse run_classifier(). */
#include "vision_infer.h"
#include "vision_model.h"
#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "vision_infer";

#if VISION_MODEL_AVAILABLE
#include VISION_MODEL_HEADER

static_assert(EI_CLASSIFIER_INPUT_WIDTH == VISION_IMG_W && EI_CLASSIFIER_INPUT_HEIGHT == VISION_IMG_H,
              "model input must be 96x96 (VISION_IMG_W/H)");
static_assert(EI_CLASSIFIER_OBJECT_DETECTION == 1, "a FOMO object-detection model is expected");

static const uint8_t *s_img;

/* EI wants packed RGB as float; grayscale -> r = g = b */
static int get_data(size_t offset, size_t length, float *out)
{
    for (size_t i = 0; i < length; i++) {
        uint32_t g = s_img[offset + i];
        out[i] = (float)((g << 16) | (g << 8) | g);
    }
    return 0;
}

extern "C" esp_err_t vision_infer_init(void)
{
    ESP_LOGI(TAG, "model %s: input %dx%d, %d label(s)", VISION_MODEL_PROJECT_NAME,
             EI_CLASSIFIER_INPUT_WIDTH, EI_CLASSIFIER_INPUT_HEIGHT, EI_CLASSIFIER_LABEL_COUNT);
    return ESP_OK;
}

extern "C" esp_err_t vision_infer_run(const uint8_t *gray, ct_point_t *out, size_t max,
                                      size_t *n, uint32_t *infer_ms)
{
    signal_t sig;
    sig.total_length = EI_CLASSIFIER_INPUT_WIDTH * EI_CLASSIFIER_INPUT_HEIGHT;
    sig.get_data = &get_data;
    s_img = gray;

    ei_impulse_result_t res = {};
    int64_t t0 = esp_timer_get_time();
    EI_IMPULSE_ERROR e = run_classifier(&sig, &res, false);
    *infer_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    *n = 0;
    if (e != EI_IMPULSE_OK) {
        ESP_LOGD(TAG, "run_classifier error %d", (int)e);
        return ESP_FAIL;
    }
    size_t k = 0;
    for (size_t i = 0; i < res.bounding_boxes_count && k < max; i++) {
        const ei_impulse_result_bounding_box_t &bb = res.bounding_boxes[i];
        if (bb.value < VISION_MIN_CONFIDENCE) continue;
        out[k].x = bb.x + bb.width / 2.0f;
        out[k].y = bb.y + bb.height / 2.0f;
        k++;
    }
    *n = k;
    return ESP_OK;
}

#else  /* no model compiled in */

extern "C" esp_err_t vision_infer_init(void)
{
    ESP_LOGW(TAG, "no Edge Impulse model in components/camera_vision/ei_model/: "
                  "camera runs, vision stays unhealthy");
    return ESP_ERR_NOT_FOUND;
}

extern "C" esp_err_t vision_infer_run(const uint8_t *gray, ct_point_t *out, size_t max,
                                      size_t *n, uint32_t *infer_ms)
{
    *n = 0;
    *infer_ms = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif

extern "C" const char *vision_infer_model_name(void) { return VISION_MODEL_PROJECT_NAME; }
