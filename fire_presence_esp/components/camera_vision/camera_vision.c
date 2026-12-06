#include "camera_vision.h"
#include "config.h"
#include "vision_infer.h"
#include "vision_model.h"

#include <stdlib.h>
#include <string.h>
#include "esp_camera.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "img_converters.h"

static const char *TAG = "vision";

static portMUX_TYPE      s_snap_lock = portMUX_INITIALIZER_UNLOCKED;
static vision_snapshot_t s_snap;          /* .healthy is derived in get_snapshot() */
static int64_t           s_last_ok_us;    /* guarded by s_snap_lock */
static int64_t           s_state_since_us; /* guarded by s_snap_lock */
static bool              s_cam_ok;
static TaskHandle_t      s_task;

static inline int64_t now_us(void) { return esp_timer_get_time(); }

/* ---- picture on request (R20) ----
 * Hand-off between the requester (HTTP task) and the vision task. The state
 * lives under a spinlock so a requester that times out can leave safely:
 * the vision task then frees the picture itself. */
typedef enum { CAP_IDLE, CAP_PENDING, CAP_BUSY, CAP_DONE, CAP_ABANDONED } cap_state_t;
static portMUX_TYPE       s_cap_lock = portMUX_INITIALIZER_UNLOCKED;
static cap_state_t        s_cap_state;
static uint8_t           *s_cap_buf;
static size_t             s_cap_len;
static esp_err_t          s_cap_err;
static SemaphoreHandle_t  s_cap_req;     /* requester -> vision (a semaphore, not a task
                                            notification: esp-dl's workers sync inside
                                            the vision task during inference) */
static StaticSemaphore_t  s_cap_req_buf;
static SemaphoreHandle_t  s_cap_done;    /* vision -> requester */
static StaticSemaphore_t  s_cap_done_buf;
static SemaphoreHandle_t  s_cap_mutex;   /* one request at a time */
static StaticSemaphore_t  s_cap_mutex_buf;
static uint32_t           s_cap_count;

static void set_state(vision_state_t st, const char *detail)
{
    portENTER_CRITICAL(&s_snap_lock);
    s_snap.state = st;
    s_snap.detail = detail ? detail : "";
    s_state_since_us = now_us();
    portEXIT_CRITICAL(&s_snap_lock);
}

const char *camera_vision_state_name(vision_state_t st)
{
    switch (st) {
    case VISION_ST_DISABLED:      return "disabled";
    case VISION_ST_NO_PSRAM:      return "no_psram";
    case VISION_ST_CAMERA_FAILED: return "camera_failed";
    case VISION_ST_WAIT_START:    return "wait_start";
    case VISION_ST_LOADING_MODEL: return "loading_model";
    case VISION_ST_MODEL_FAILED:  return "model_failed";
    case VISION_ST_WARMING_UP:    return "warming_up";
    case VISION_ST_CAPTURING:     return "capturing";
    case VISION_ST_INFERRING:     return "inferring";
    case VISION_ST_IDLE:          return "idle";
    }
    return "?";
}

static void log_budget(const char *when)
{
    ESP_LOGI(TAG, "memory %s: internal free %u (min %u), PSRAM free %u (min %u, largest %u) of %u",
             when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             (unsigned)esp_psram_get_size());
}

esp_err_t camera_vision_init(void)
{
    if (!VISION_ENABLED) {
        set_state(VISION_ST_DISABLED, NULL);
        ESP_LOGI(TAG, "disabled by config (VISION_ENABLED 0)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!esp_psram_is_initialized()) {
        set_state(VISION_ST_NO_PSRAM, NULL);
        ESP_LOGE(TAG, "PSRAM not found or not initialised: vision OFF, node continues without it");
        return ESP_ERR_NOT_FOUND;
    }
    log_budget("before camera");

    camera_config_t cfg = {
        .pin_pwdn = CAM_PIN_PWDN,     .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,     .pin_sccb_sda = CAM_PIN_SIOD, .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_d7 = CAM_PIN_Y9, .pin_d6 = CAM_PIN_Y8, .pin_d5 = CAM_PIN_Y7, .pin_d4 = CAM_PIN_Y6,
        .pin_d3 = CAM_PIN_Y5, .pin_d2 = CAM_PIN_Y4, .pin_d1 = CAM_PIN_Y3, .pin_d0 = CAM_PIN_Y2,
        .pin_vsync = CAM_PIN_VSYNC,   .pin_href = CAM_PIN_HREF,     .pin_pclk = CAM_PIN_PCLK,
        .xclk_freq_hz = CAM_XCLK_HZ,
        .ledc_timer = LEDC_TIMER_0,   .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = VISION_FRAMESIZE,
        .jpeg_quality = 12,           /* unused for RGB565 */
        .fb_count = VISION_FB_COUNT,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,   /* one buffer; stale frame is dropped per picture */
    };
    /* PSRAM DMA: the camera writes straight into the PSRAM frame buffer
     * instead of a 30 KB internal bounce buffer (internal RAM is what Wi-Fi,
     * BLE and esp-dl compete for); the driver invalidates the cache on fb_get.
     * Before init this call only sets the mode and reports INVALID_STATE. */
    if (VISION_CAMERA_PSRAM_DMA) esp_camera_set_psram_mode(true);
    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        set_state(VISION_ST_CAMERA_FAILED, esp_err_to_name(err));
        ESP_LOGE(TAG, "camera init failed (%s): no camera attached? vision OFF", esp_err_to_name(err));
        return err;
    }
    sensor_t *s = esp_camera_sensor_get();
    ESP_LOGI(TAG, "camera PID 0x%02x, RGB565 framesize %d, %d PSRAM frame buffer(s)",
             s ? s->id.PID : 0, (int)VISION_FRAMESIZE, VISION_FB_COUNT);
    s_cam_ok = true;
    set_state(VISION_ST_WAIT_START, NULL);
    log_budget("after camera init");
    return ESP_OK;
}

static void lock_auto_controls(void)
{
    sensor_t *s = esp_camera_sensor_get();
    if (!s) return;
    if (s->set_exposure_ctrl) s->set_exposure_ctrl(s, 0);
    if (s->set_gain_ctrl)     s->set_gain_ctrl(s, 0);
    if (s->set_whitebal)      s->set_whitebal(s, 0);
    if (s->set_awb_gain)      s->set_awb_gain(s, 0);
    ESP_LOGI(TAG, "AEC/AGC/AWB locked after %d ms warm-up", VISION_WARMUP_MS);
}

/* Vision task only. Takes a fresh frame (the queued one is stale) and
 * encodes it; the raw frame goes straight back to the driver. */
static void serve_capture(void)
{
    portENTER_CRITICAL(&s_cap_lock);
    bool mine = s_cap_state == CAP_PENDING;
    if (mine) s_cap_state = CAP_BUSY;
    portEXIT_CRITICAL(&s_cap_lock);
    if (!mine) return;

    uint8_t *jpg = NULL;
    size_t len = 0;
    esp_err_t err = ESP_FAIL;
    int64_t t0 = now_us();
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) esp_camera_fb_return(fb);
    fb = esp_camera_fb_get();
    if (fb) {
#if CAPTURE_HTTP_ENABLED   /* the JPEG encoder costs ~7.4 KB internal RAM (static tables) */
        err = frame2jpg(fb, CAPTURE_JPEG_QUALITY, &jpg, &len) ? ESP_OK : ESP_ERR_NO_MEM;
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
        esp_camera_fb_return(fb);
    }
    ESP_LOGI(TAG, "capture on request: %s, %u bytes JPEG in %lld ms", esp_err_to_name(err),
             (unsigned)len, (long long)((now_us() - t0) / 1000));

    portENTER_CRITICAL(&s_cap_lock);
    bool abandoned = s_cap_state == CAP_ABANDONED;
    if (abandoned) {
        s_cap_state = CAP_IDLE;
    } else {
        s_cap_buf = jpg;
        s_cap_len = len;
        s_cap_err = err;
        s_cap_state = CAP_DONE;
    }
    portEXIT_CRITICAL(&s_cap_lock);
    if (abandoned) free(jpg);          /* requester gave up: nobody gets it */
    else           xSemaphoreGive(s_cap_done);
}

/* Sleep for ms, but serve picture requests meanwhile (vision task only). */
static void wait_serving(int64_t ms)
{
    int64_t deadline = now_us() + ms * 1000;
    for (;;) {
        int64_t left = (deadline - now_us()) / 1000;
        if (left <= 0) return;
        if (xSemaphoreTake(s_cap_req, pdMS_TO_TICKS(left)) == pdTRUE) serve_capture();
    }
}

esp_err_t camera_vision_capture_jpeg(uint32_t timeout_ms, uint8_t **jpg, size_t *len)
{
    *jpg = NULL;
    *len = 0;
    if (!s_cam_ok || !s_task || !s_cap_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_cap_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return ESP_ERR_TIMEOUT;

    xSemaphoreTake(s_cap_done, 0);     /* drop a signal left by an abandoned request */
    portENTER_CRITICAL(&s_cap_lock);
    s_cap_state = CAP_PENDING;
    portEXIT_CRITICAL(&s_cap_lock);
    xSemaphoreGive(s_cap_req);

    bool signalled = xSemaphoreTake(s_cap_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    esp_err_t err = ESP_ERR_TIMEOUT;
    portENTER_CRITICAL(&s_cap_lock);
    if (s_cap_state == CAP_DONE) {     /* also catches a result that raced the timeout */
        *jpg = s_cap_buf;
        *len = s_cap_len;
        err = s_cap_err;
        s_cap_buf = NULL;
        s_cap_state = CAP_IDLE;
    } else if (s_cap_state == CAP_PENDING) {
        s_cap_state = CAP_IDLE;         /* never picked up: withdraw */
    } else if (s_cap_state == CAP_BUSY) {
        s_cap_state = CAP_ABANDONED;    /* vision frees it when done */
    }
    portEXIT_CRITICAL(&s_cap_lock);
    (void)signalled;
    if (err == ESP_OK) s_cap_count++;
    xSemaphoreGive(s_cap_mutex);
    return err;
}

static void publish(bool ok, uint32_t people, uint32_t infer_ms, uint32_t frames)
{
    portENTER_CRITICAL(&s_snap_lock);
    s_snap.inference_ms = infer_ms;
    s_snap.frames = frames;
    if (ok) {
        s_snap.occupancy = people;
        s_last_ok_us = now_us();
    }
    portEXIT_CRITICAL(&s_snap_lock);
}

/* Lowest priority on core 1. The dual-core inference wakes esp-dl's worker
 * on core 0 at this same priority, so it only fills core-0 idle time. */
static void vision_task(void *arg)
{
    /* model load: seconds of flash reads, done here so boot is not delayed */
    set_state(VISION_ST_LOADING_MODEL, NULL);
    if (vision_infer_init() != ESP_OK) {
        set_state(VISION_ST_MODEL_FAILED, vision_infer_last_error());
        ESP_LOGE(TAG, "model \"%s\" not loaded (%s): vision OFF, camera stopped",
                 vision_infer_model_name(), vision_infer_last_error());
        esp_camera_deinit();
        s_cam_ok = false;
        /* park instead of self-delete: a task created WithCaps must not
         * free its own PSRAM stack. Costs only that PSRAM. */
        for (;;) vTaskDelay(portMAX_DELAY);
    }
    ESP_LOGI(TAG, "model \"%s\"; assumptions: %s", vision_infer_model_name(), VISION_MODEL_ASSUMPTIONS);
    log_budget("after model load");

    set_state(VISION_ST_WARMING_UP, NULL);
    wait_serving(VISION_WARMUP_MS);   /* auto exposure settles meanwhile */
    if (VISION_LOCK_AUTO_CONTROLS) lock_auto_controls();

    uint32_t frames = 0;
    bool first = true;
    for (;;) {
        int64_t t0 = now_us();

        /* with one buffer the queued frame is from the previous cycle: drop it */
        set_state(VISION_ST_CAPTURING, NULL);
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) esp_camera_fb_return(fb);
        fb = esp_camera_fb_get();

        uint32_t people = 0, infer_ms = 0;
        bool ok = false;
        if (!fb) {
            ESP_LOGW(TAG, "no frame from camera");
        } else if (fb->format != PIXFORMAT_RGB565 || fb->len < (size_t)fb->width * fb->height * 2) {
            ESP_LOGW(TAG, "unexpected frame format %d, %ux%u", fb->format,
                     (unsigned)fb->width, (unsigned)fb->height);
            esp_camera_fb_return(fb);
        } else {
            set_state(VISION_ST_INFERRING, NULL);
            ok = vision_infer_run(fb->buf, fb->width, fb->height, &people, &infer_ms) == ESP_OK;
            esp_camera_fb_return(fb);   /* image data is never kept past this point */
        }
        if (ok) frames++;
        publish(ok, people, infer_ms, frames);
        set_state(VISION_ST_IDLE, fb ? (ok ? NULL : "inference failed") : "no frame from camera");

        if (ok && first) {   /* activation buffers are allocated by now */
            log_budget("after first inference");
            ESP_LOGI(TAG, "vision stack free %u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            first = false;
        }
        ESP_LOGI(TAG, "people=%lu infer=%lums frame#%lu ok=%d", (unsigned long)people,
                 (unsigned long)infer_ms, (unsigned long)frames, ok);

        /* start-to-start period; always sleep a little even after an overrun */
        int64_t left_ms = (int64_t)VISION_CAPTURE_PERIOD_MS - (now_us() - t0) / 1000;
        /* picture requests are served here, between inferences */
        wait_serving(left_ms > VISION_MIN_YIELD_MS ? left_ms : VISION_MIN_YIELD_MS);
    }
}

esp_err_t camera_vision_start(void)
{
    if (!s_cam_ok) return ESP_ERR_INVALID_STATE;
    s_cap_req = xSemaphoreCreateBinaryStatic(&s_cap_req_buf);
    s_cap_done = xSemaphoreCreateBinaryStatic(&s_cap_done_buf);
    s_cap_mutex = xSemaphoreCreateMutexStatic(&s_cap_mutex_buf);
    /* stack in PSRAM: allowed because this task never writes flash (the only
     * time a PSRAM stack is unreachable is while the flash cache is off) */
    if (xTaskCreatePinnedToCoreWithCaps(vision_task, "vision", VISION_TASK_STACK, NULL,
                                        VISION_TASK_PRIO, &s_task, CORE_VISION,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void camera_vision_get_snapshot(vision_snapshot_t *out)
{
    portENTER_CRITICAL(&s_snap_lock);
    *out = s_snap;
    int64_t last_ok = s_last_ok_us;
    int64_t since = s_state_since_us;
    portEXIT_CRITICAL(&s_snap_lock);

    if (!out->detail) out->detail = "";
    out->state_ms = since ? (uint32_t)((now_us() - since) / 1000) : 0;
    if (!s_cam_ok || last_ok == 0) {
        out->healthy = false;      /* never analysed a picture yet: no fake zero */
        out->age_ms = 0;
        return;
    }
    int64_t age_us = now_us() - last_ok;
    out->age_ms = (uint32_t)(age_us / 1000);
    /* one failed picture keeps the last count; no result for
     * VISION_HEALTH_TIMEOUT_MS (3 periods) -> unhealthy (R17) */
    out->healthy = age_us <= (int64_t)VISION_HEALTH_TIMEOUT_MS * 1000;
}
