#include "camera_vision.h"
#include "config.h"
#include "vision_infer.h"
#include "vision_model.h"

#include <string.h>
#include "esp_camera.h"
#include "img_converters.h"
#include <stdlib.h>
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "vision";

static portMUX_TYPE      s_snap_lock = portMUX_INITIALIZER_UNLOCKED;
static vision_snapshot_t s_snap;
static volatile int64_t  s_last_frame_us;
static bool              s_cam_ok, s_model_ok;
static uint8_t          *s_scaled;   /* 96x96 PSRAM buffer, used only if the frame size differs */

/* debug capture hand-over between an HTTP task (core 0) and the vision task */
static portMUX_TYPE      s_cap_spin = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_cap_lock, s_cap_done;
static bool              s_cap_req, s_cap_waiting;
static uint8_t          *s_cap_buf;
static size_t            s_cap_len;

/* brightness statistics of the last frame (0..255 luma) */
typedef struct { uint8_t min, max; uint32_t zero_px, pixels; } luma_stats_t;

static luma_stats_t frame_luma(const camera_fb_t *fb)
{
    luma_stats_t st = { .min = 255, .max = 0 };
    size_t n = (size_t)fb->width * fb->height;
    for (size_t i = 0; i < n; i++) {
        uint8_t y;
        if (fb->format == PIXFORMAT_RGB565) {
            uint16_t p = (uint16_t)(fb->buf[2 * i] << 8 | fb->buf[2 * i + 1]);   /* big-endian */
            uint32_t r = (p >> 11) & 0x1f, g = (p >> 5) & 0x3f, b = p & 0x1f;
            r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
            y = (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
        } else {
            y = fb->buf[i];   /* grayscale */
        }
        if (y < st.min) st.min = y;
        if (y > st.max) st.max = y;
        if (y == 0) st.zero_px++;
    }
    st.pixels = n;
    return st;
}

/* vision task: serve a pending capture request from this frame */
static void serve_capture(camera_fb_t *fb)
{
    bool want;
    portENTER_CRITICAL(&s_cap_spin);
    want = s_cap_req;
    s_cap_req = false;
    portEXIT_CRITICAL(&s_cap_spin);
    if (!want) return;

    uint8_t *jpg = NULL;
    size_t len = 0;
    if (!frame2jpg(fb, DEBUG_CAPTURE_JPEG_QUALITY, &jpg, &len)) jpg = NULL;

    bool delivered = false;
    portENTER_CRITICAL(&s_cap_spin);
    if (s_cap_waiting) {
        s_cap_buf = jpg;
        s_cap_len = jpg ? len : 0;
        delivered = true;
    }
    portEXIT_CRITICAL(&s_cap_spin);
    if (delivered) xSemaphoreGive(s_cap_done);
    else free(jpg);   /* requester already timed out */
}

static inline int64_t now_us(void) { return esp_timer_get_time(); }

static void log_budget(const char *when)
{
    ESP_LOGI(TAG, "memory %s: internal free %u (min %u), PSRAM free %u (min %u) of %u",
             when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)esp_psram_get_size());
}

esp_err_t camera_vision_init(void)
{
    if (!VISION_ENABLED) {
        ESP_LOGI(TAG, "disabled by config (VISION_ENABLED 0)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!esp_psram_is_initialized()) {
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
        .pixel_format = VISION_CAM_PIXFORMAT,   /* per backend, vision_model.h */
        .frame_size = VISION_CAM_FRAMESIZE,
        .jpeg_quality = 12,           /* unused for grayscale */
        .fb_count = VISION_FB_COUNT,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };
    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed (%s): no camera attached? vision OFF", esp_err_to_name(err));
        return err;
    }
    sensor_t *s = esp_camera_sensor_get();
    ESP_LOGI(TAG, "camera PID 0x%02x, %s, %d PSRAM frame buffers, GRAB_LATEST",
             s ? s->id.PID : 0,
             VISION_CAM_PIXFORMAT == PIXFORMAT_GRAYSCALE ? "grayscale" : "RGB565", VISION_FB_COUNT);

    s_scaled = heap_caps_malloc(VISION_IMG_W * VISION_IMG_H, MALLOC_CAP_SPIRAM);
    if (!s_scaled) {
        ESP_LOGE(TAG, "PSRAM alloc for scale buffer failed: vision OFF");
        esp_camera_deinit();
        return ESP_ERR_NO_MEM;
    }


    s_model_ok = (vision_infer_init() == ESP_OK);
    ESP_LOGI(TAG, "model \"%s\" %s; assumptions: %s", vision_infer_model_name(),
             s_model_ok ? "loaded" : "MISSING", VISION_MODEL_ASSUMPTIONS);
    s_cam_ok = true;
    log_budget("after camera init");
    return ESP_OK;
}

#if VISION_BACKEND == VISION_BACKEND_EI
/* Returns a 96x96 grayscale image: the frame itself or a nearest-neighbour
 * downscale into s_scaled. NULL if the format is unusable. */
static const uint8_t *frame_to_96(const camera_fb_t *fb)
{
    if (fb->format != PIXFORMAT_GRAYSCALE || fb->len < fb->width * fb->height) return NULL;
    if (fb->width == VISION_IMG_W && fb->height == VISION_IMG_H) return fb->buf;
    /* centre-crop to square, then downscale */
    size_t side = fb->width < fb->height ? fb->width : fb->height;
    size_t x0 = (fb->width - side) / 2, y0 = (fb->height - side) / 2;
    for (size_t y = 0; y < VISION_IMG_H; y++) {
        const uint8_t *row = fb->buf + (y0 + y * side / VISION_IMG_H) * fb->width + x0;
        for (size_t x = 0; x < VISION_IMG_W; x++) {
            s_scaled[y * VISION_IMG_W + x] = row[x * side / VISION_IMG_W];
        }
    }
    return s_scaled;
}
#endif

static void lock_auto_controls(void)
{
    sensor_t *s = esp_camera_sensor_get();
    if (!s) return;
    /* freeze the values the auto loops settled on during warm-up */
    if (s->set_exposure_ctrl) s->set_exposure_ctrl(s, 0);
    if (s->set_gain_ctrl)     s->set_gain_ctrl(s, 0);
    if (s->set_whitebal)      s->set_whitebal(s, 0);
    if (s->set_awb_gain)      s->set_awb_gain(s, 0);
    ESP_LOGI(TAG, "AEC/AGC/AWB locked after %d warm-up frames", VISION_WARMUP_FRAMES);
}

static void vision_task(void *arg)
{
    const int64_t period_us = 1000000 / VISION_TARGET_FPS;
    vision_point_t pts[VISION_MAX_DETECTIONS];
    uint32_t frames = 0, infer_ms = 0;
    float fps = 0;
    int64_t prev_frame_us = 0, last_log_us = 0;
    bool budget_logged = false, size_warned = false;

    for (;;) {
        int64_t t0 = now_us();
        camera_fb_t *fb = esp_camera_fb_get();   /* driver-side timeout, not a busy wait */
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(VISION_MIN_YIELD_MS));
            continue;
        }
        if (!size_warned && VISION_BACKEND == VISION_BACKEND_EI &&
            (fb->width != VISION_IMG_W || fb->height != VISION_IMG_H)) {
            ESP_LOGW(TAG, "camera delivers %ux%u: crop + downscale to %dx%d",
                     (unsigned)fb->width, (unsigned)fb->height, VISION_IMG_W, VISION_IMG_H);
            size_warned = true;
        }

        luma_stats_t luma = frame_luma(fb);
        if (DEBUG_CAPTURE_HTTP_ENABLED) serve_capture(fb);

        size_t n = 0;
        bool infer_ok = false;
#if VISION_BACKEND == VISION_BACKEND_EI
        const uint8_t *img = frame_to_96(fb);   /* grayscale 96x96 */
        int iw = VISION_IMG_W, ih = VISION_IMG_H;
#else
        const uint8_t *img = fb->buf;           /* model resizes the frame itself */
        int iw = fb->width, ih = fb->height;
#endif
        if (img && s_model_ok) {
            infer_ok = vision_infer_run(img, iw, ih, pts, VISION_MAX_DETECTIONS, &n, &infer_ms) == ESP_OK;
        }
        esp_camera_fb_return(fb);   /* image data is never kept past this point */

        if (++frames == VISION_WARMUP_FRAMES) lock_auto_controls();

        int64_t now = now_us();
        if (prev_frame_us) {
            float inst = 1e6f / (float)(now - prev_frame_us);
            fps = fps == 0 ? inst : fps + VISION_FPS_SMOOTHING * (inst - fps);
        }
        prev_frame_us = now;
        s_last_frame_us = now;

        portENTER_CRITICAL(&s_snap_lock);
        s_snap = (vision_snapshot_t){
            .healthy = s_model_ok && infer_ok,
            .people = (uint32_t)n,
            .fps = fps, .inference_ms = infer_ms, .frames = frames,
        };
        portEXIT_CRITICAL(&s_snap_lock);

        if (infer_ok && !budget_logged) {   /* EI arena is allocated on first inference */
            log_budget("after first inference");
            budget_logged = true;
        }
        if (now - last_log_us >= (int64_t)VISION_LOG_MS * 1000) {
            last_log_us = now;
            ESP_LOGI(TAG, "people=%u fps=%.1f infer=%lums healthy=%d",
                     (unsigned)n, (double)fps, (unsigned long)infer_ms, s_model_ok && infer_ok);
            ESP_LOGI(TAG, "brightness min=%u max=%u, pixels with brightness 0: %lu of %lu%s",
                     luma.min, luma.max, (unsigned long)luma.zero_px, (unsigned long)luma.pixels,
                     luma.max == 0 ? "  (ALL BLACK: lens cap / no light / bad frame)" : "");
            if (n > 0) {   /* centroid coordinates only, never pixels */
                char line[16 * VISION_MAX_DETECTIONS];
                int w = 0;
                for (size_t i = 0; i < n && w < (int)sizeof(line) - 16; i++) {
                    w += snprintf(line + w, sizeof(line) - w, " (%.0f,%.0f)", (double)pts[i].x, (double)pts[i].y);
                }
                ESP_LOGI(TAG, "centroids:%s", line);
            }
        }

        /* throttle to the target FPS; always yield so idle/watchdog run */
        int64_t left_ms = (period_us - (now_us() - t0)) / 1000;
        vTaskDelay(pdMS_TO_TICKS(left_ms > VISION_MIN_YIELD_MS ? left_ms : VISION_MIN_YIELD_MS));
    }
}

esp_err_t camera_vision_start(void)
{
    if (!s_cam_ok) return ESP_ERR_INVALID_STATE;
    if (DEBUG_CAPTURE_HTTP_ENABLED) {
        s_cap_lock = xSemaphoreCreateMutex();
        s_cap_done = xSemaphoreCreateBinary();
        if (!s_cap_lock || !s_cap_done) return ESP_ERR_NO_MEM;
    }
    s_last_frame_us = now_us();   /* grace period for the first frame */
    if (xTaskCreatePinnedToCore(vision_task, "vision", VISION_TASK_STACK, NULL,
                                VISION_TASK_PRIO, NULL, CORE_VISION) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void camera_vision_get_snapshot(vision_snapshot_t *out)
{
    if (!s_cam_ok) {
        memset(out, 0, sizeof(*out));
        return;
    }
    portENTER_CRITICAL(&s_snap_lock);
    *out = s_snap;
    portEXIT_CRITICAL(&s_snap_lock);
    /* stalled camera: no frame for VISION_FRAME_TIMEOUT_MS -> unhealthy (R17) */
    if (now_us() - s_last_frame_us > (int64_t)VISION_FRAME_TIMEOUT_MS * 1000) out->healthy = false;
}

esp_err_t camera_vision_capture_jpeg(uint8_t **jpg, size_t *len, uint32_t timeout_ms)
{
    if (!DEBUG_CAPTURE_HTTP_ENABLED || !s_cam_ok || !s_cap_lock) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_cap_lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return ESP_ERR_TIMEOUT;

    xSemaphoreTake(s_cap_done, 0);   /* clear a stale signal */
    portENTER_CRITICAL(&s_cap_spin);
    s_cap_buf = NULL;
    s_cap_len = 0;
    s_cap_waiting = true;
    s_cap_req = true;                /* served from the next frame */
    portEXIT_CRITICAL(&s_cap_spin);

    bool got = xSemaphoreTake(s_cap_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;

    portENTER_CRITICAL(&s_cap_spin);
    s_cap_waiting = false;
    s_cap_req = false;
    uint8_t *buf = s_cap_buf;
    size_t n = s_cap_len;
    s_cap_buf = NULL;
    portEXIT_CRITICAL(&s_cap_spin);
    xSemaphoreGive(s_cap_lock);

    if (!got || !buf) {
        free(buf);
        return got ? ESP_FAIL : ESP_ERR_TIMEOUT;
    }
    *jpg = buf;
    *len = n;
    return ESP_OK;
}
