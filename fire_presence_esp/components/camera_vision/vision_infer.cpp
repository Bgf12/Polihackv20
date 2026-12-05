/* The only C++ in the firmware: wraps esp-dl's YOLO11n (coco_detect). */
#include "vision_infer.h"
#include "vision_model.h"
#include "config.h"

#include <new>
#include <cstdlib>
#include "coco_detect.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "vision_infer";

/* ---- C++ heap policy -------------------------------------------------
 * esp-dl builds its graph from hundreds of small C++ objects. With the
 * default policy (malloc < 16 KB -> internal RAM) they drain the internal
 * RAM that Wi-Fi, mesh and NimBLE need. operator new is replaced so that
 * allocations made BY THE VISION TASK prefer PSRAM; every other task keeps
 * the normal malloc() behaviour. (The rest of the firmware is C; this file
 * is the only C++ besides esp-dl itself.) */
static TaskHandle_t s_vision_task;

static void *vision_aware_alloc(std::size_t n)
{
    if (n == 0) n = 1;
    if (s_vision_task && xTaskGetCurrentTaskHandle() == s_vision_task) {
        return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    }
    return std::malloc(n);
}

void *operator new(std::size_t n)
{
    void *p = vision_aware_alloc(n);
    if (!p) abort();   /* built without exceptions: same outcome as std::bad_alloc */
    return p;
}
void *operator new[](std::size_t n) { return operator new(n); }
void *operator new(std::size_t n, const std::nothrow_t &) noexcept { return vision_aware_alloc(n); }
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept { return vision_aware_alloc(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

/* coco_detect's Yolo11n always runs single-core. This subclass repeats its
 * three steps but asks esp-dl for the dual-core runtime: conv layers are
 * split between the dl_mc0 (core 0) and dl_mc1 (core 1) workers. */
class RoomDetector : public coco_detect::Yolo11n {
public:
    explicit RoomDetector(const char *file)
        : Yolo11n(file, VISION_MIN_CONFIDENCE, Yolo11n::default_nms_thr)
    {
        set_score_thr(VISION_MIN_CONFIDENCE);   /* fewer boxes into NMS */
    }

    std::list<dl::detect::result_t> &run(const dl::image::img_t &img) override
    {
        m_image_preprocessor->preprocess(img);   /* letterbox + quantise into the input tensor */
        m_model->run(VISION_DUAL_CORE ? dl::RUNTIME_MODE_MULTI_CORE : dl::RUNTIME_MODE_SINGLE_CORE);
        m_postprocessor->clear_result();
        m_postprocessor->postprocess();
        return m_postprocessor->get_result(img.width, img.height);
    }
};

static RoomDetector *s_det;
static char         s_err[64];   /* written once before vision reports MODEL_FAILED */

extern "C" esp_err_t vision_infer_init(void)
{
    /* esp-dl aborts on a failed allocation, so check before loading: a node
     * without enough PSRAM must keep running BLE + mesh (R17) */
    size_t need = VISION_MODEL_PSRAM_BYTES + VISION_PSRAM_RESERVE;
    size_t free_ps = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (free_ps < need) {
        ESP_LOGE(TAG, "PSRAM free %u < %u needed for %s: vision OFF",
                 (unsigned)free_ps, (unsigned)need, VISION_MODEL_FILE);
        snprintf(s_err, sizeof(s_err), "psram_free %u < %u", (unsigned)free_ps, (unsigned)need);
        return ESP_ERR_NO_MEM;
    }
    s_vision_task = xTaskGetCurrentTaskHandle();   /* from here on: PSRAM-first C++ heap */
    size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int64_t t0 = esp_timer_get_time();
    s_det = new (std::nothrow) RoomDetector(VISION_MODEL_FILE);
    if (!s_det) {
        snprintf(s_err, sizeof(s_err), "model alloc failed");
        return ESP_ERR_NO_MEM;
    }
    size_t internal_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "%s loaded in %lld ms, input %dx%d, %s runtime, internal RAM used %d bytes",
             VISION_MODEL_FILE, (esp_timer_get_time() - t0) / 1000, VISION_MODEL_INPUT,
             VISION_MODEL_INPUT, VISION_DUAL_CORE ? "dual-core" : "single-core",
             (int)internal_before - (int)internal_after);

    /* networking keeps priority: give the model back if it left too little */
    if (internal_after < VISION_MIN_INTERNAL_FREE) {
        ESP_LOGE(TAG, "internal RAM free %u < %u after model load: model unloaded, vision OFF",
                 (unsigned)internal_after, (unsigned)VISION_MIN_INTERNAL_FREE);
        snprintf(s_err, sizeof(s_err), "internal_free %u < %u after load", (unsigned)internal_after,
                 (unsigned)VISION_MIN_INTERNAL_FREE);
        delete s_det;
        s_det = nullptr;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

extern "C" esp_err_t vision_infer_run(const uint8_t *rgb565, int w, int h, uint32_t *people,
                                      uint32_t *infer_ms)
{
    *people = 0;
    *infer_ms = 0;
    if (!s_det) return ESP_ERR_INVALID_STATE;

    dl::image::img_t img = {
        .data = (void *)rgb565,
        .width = (uint16_t)w,
        .height = (uint16_t)h,
        .pix_type = VISION_RGB565_BIG_ENDIAN ? dl::image::DL_IMAGE_PIX_TYPE_RGB565BE
                                             : dl::image::DL_IMAGE_PIX_TYPE_RGB565LE,
    };
    int64_t t0 = esp_timer_get_time();
    std::list<dl::detect::result_t> &res = s_det->run(img);
    *infer_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);

    uint32_t n = 0;
    for (const auto &r : res) {
        if (r.category != VISION_PERSON_CLASS || r.score < VISION_MIN_CONFIDENCE) continue;
        n++;
        /* box corners only (frame pixel coordinates), never image data */
        ESP_LOGD(TAG, "person %.2f [%d,%d,%d,%d]", (double)r.score, r.box[0], r.box[1], r.box[2], r.box[3]);
    }
    *people = n;
    return ESP_OK;
}

extern "C" const char *vision_infer_model_name(void) { return VISION_MODEL_FILE; }
extern "C" const char *vision_infer_last_error(void) { return s_err; }
