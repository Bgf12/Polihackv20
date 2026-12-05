/* The only C++ in the firmware: wraps the Edge Impulse run_classifier(). */
#include "vision_infer.h"
#include "vision_model.h"
#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "vision_infer";

#if VISION_BACKEND == VISION_BACKEND_EI && VISION_MODEL_AVAILABLE
/* third-party SDK headers: do not report their warnings */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcpp"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include VISION_MODEL_HEADER
#pragma GCC diagnostic pop
#include "esp_heap_caps.h"

#define EI_W EI_CLASSIFIER_INPUT_WIDTH
#define EI_H EI_CLASSIFIER_INPUT_HEIGHT

static_assert(EI_W <= VISION_IMG_W && EI_H <= VISION_IMG_H,
              "model input must not be larger than the camera frame (VISION_IMG_W/H)");
static_assert(EI_CLASSIFIER_OBJECT_DETECTION == 1, "a FOMO object-detection model is expected");

static uint8_t s_in[EI_W * EI_H];   /* model-sized copy of the frame (small, internal RAM) */

/* EI wants packed RGB as float; grayscale -> r = g = b */
static int get_data(size_t offset, size_t length, float *out)
{
    for (size_t i = 0; i < length; i++) {
        uint32_t g = s_in[offset + i];
        out[i] = (float)((g << 16) | (g << 8) | g);
    }
    return 0;
}

/* Box-average downscale VISION_IMG_W x VISION_IMG_H -> EI_W x EI_H */
static void downscale(const uint8_t *src)
{
    for (int y = 0; y < EI_H; y++) {
        int y0 = y * VISION_IMG_H / EI_H, y1 = (y + 1) * VISION_IMG_H / EI_H;
        for (int x = 0; x < EI_W; x++) {
            int x0 = x * VISION_IMG_W / EI_W, x1 = (x + 1) * VISION_IMG_W / EI_W;
            uint32_t sum = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) sum += src[yy * VISION_IMG_W + xx];
            s_in[y * EI_W + x] = (uint8_t)(sum / ((y1 - y0) * (x1 - x0)));
        }
    }
}

/* Edge Impulse allocations (tensor arena etc.): large blocks go to PSRAM,
 * overriding the SDK's weak malloc-based defaults. */
void *ei_malloc(size_t size)
{
    void *p = NULL;
    if (VISION_EI_ARENA_IN_PSRAM && size >= VISION_EI_PSRAM_MIN_BYTES) {
        p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void *ei_calloc(size_t n, size_t size)
{
    void *p = ei_malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void ei_free(void *ptr) { heap_caps_free(ptr); }

extern "C" esp_err_t vision_infer_init(void)
{
    ESP_LOGI(TAG, "model %s: input %dx%d (camera %dx%d is downscaled), %d label(s), first: \"%s\"",
             VISION_MODEL_PROJECT_NAME, EI_W, EI_H, VISION_IMG_W, VISION_IMG_H,
             EI_CLASSIFIER_LABEL_COUNT, ei_classifier_inferencing_categories[0]);
    ESP_LOGI(TAG, "tensor arena %s (blocks >= %d B), ESP-NN off (reference kernels)",
             VISION_EI_ARENA_IN_PSRAM ? "in PSRAM" : "in internal RAM", VISION_EI_PSRAM_MIN_BYTES);
    return ESP_OK;
}

extern "C" esp_err_t vision_infer_run(const uint8_t *gray, int w, int h, vision_point_t *out, size_t max,
                                      size_t *n, uint32_t *infer_ms)
{
    if (w != VISION_IMG_W || h != VISION_IMG_H) return ESP_ERR_INVALID_SIZE;   /* camera_vision prepares 96x96 */
    if (EI_W == VISION_IMG_W && EI_H == VISION_IMG_H) memcpy(s_in, gray, sizeof(s_in));
    else downscale(gray);

    signal_t sig;
    sig.total_length = EI_W * EI_H;
    sig.get_data = &get_data;

    ei_impulse_result_t res = {};
    int64_t t0 = esp_timer_get_time();
    EI_IMPULSE_ERROR e = run_classifier(&sig, &res, false);
    *infer_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    *n = 0;
    if (e != EI_IMPULSE_OK) {
        ESP_LOGD(TAG, "run_classifier error %d", (int)e);
        return ESP_FAIL;
    }
    /* centroids back in camera (96x96) pixel coordinates */
    const float sx = (float)VISION_IMG_W / EI_W, sy = (float)VISION_IMG_H / EI_H;
    size_t k = 0;
    for (size_t i = 0; i < res.bounding_boxes_count && k < max; i++) {
        const ei_impulse_result_bounding_box_t &bb = res.bounding_boxes[i];
        if (bb.value < VISION_MIN_CONFIDENCE) continue;
        out[k].x = (bb.x + bb.width / 2.0f) * sx;
        out[k].y = (bb.y + bb.height / 2.0f) * sy;
        k++;
    }
    *n = k;
    return ESP_OK;
}

#elif VISION_BACKEND == VISION_BACKEND_ESPDL
#include <new>
#include "pedestrian_detect.hpp"

static PedestrianDetect *s_det;

extern "C" esp_err_t vision_infer_init(void)
{
    s_det = new (std::nothrow) PedestrianDetect(PedestrianDetect::PICO_S8_V1, false);   /* load now */
    if (!s_det) {
        ESP_LOGE(TAG, "out of memory creating PedestrianDetect");
        return ESP_ERR_NO_MEM;
    }
    s_det->set_score_thr(VISION_MIN_CONFIDENCE);   /* overrides the model's built-in 0.7 */
    ESP_LOGI(TAG, "model %s loaded (ESP-DL, weights in flash rodata, buffers in PSRAM), score >= %.2f",
             VISION_MODEL_PROJECT_NAME, (double)VISION_MIN_CONFIDENCE);
    return ESP_OK;
}

extern "C" esp_err_t vision_infer_run(const uint8_t *img, int w, int h, vision_point_t *out, size_t max,
                                      size_t *n, uint32_t *infer_ms)
{
    dl::image::img_t im;
    im.data = (void *)img;
    im.width = (uint16_t)w;
    im.height = (uint16_t)h;
    im.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565BE;   /* OV2640 RGB565 byte order */

    int64_t t0 = esp_timer_get_time();
    std::list<dl::detect::result_t> &res = s_det->run(im);
    *infer_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);

    /* box centre, scaled from capture size to tracker coordinates */
    const float sx = (float)VISION_IMG_W / w, sy = (float)VISION_IMG_H / h;
    size_t k = 0;
    for (const auto &r : res) {
        if (k >= max) break;
        if (r.score < VISION_MIN_CONFIDENCE || r.box.size() < 4) continue;
        out[k].x = (r.box[0] + r.box[2]) / 2.0f * sx;
        out[k].y = (r.box[1] + r.box[3]) / 2.0f * sy;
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

extern "C" esp_err_t vision_infer_run(const uint8_t *img, int w, int h, vision_point_t *out, size_t max,
                                      size_t *n, uint32_t *infer_ms)
{
    *n = 0;
    *infer_ms = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif

extern "C" const char *vision_infer_model_name(void) { return VISION_MODEL_PROJECT_NAME; }
