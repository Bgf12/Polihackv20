#include "camera_vision.h"
#include "config.h"
#include "vision_infer.h"
#include "vision_model.h"
#include "centroid_tracker.h"

#include <string.h>
#include "esp_camera.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "vision";

static portMUX_TYPE      s_snap_lock = portMUX_INITIALIZER_UNLOCKED;
static vision_snapshot_t s_snap;
static volatile int64_t  s_last_frame_us;
static bool              s_cam_ok, s_model_ok;
static uint8_t          *s_scaled;   /* 96x96 PSRAM buffer, used only if the frame size differs */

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

    const ct_config_t tc = {
        .max_match_distance = TRACKER_MAX_MATCH_DIST_PX,
        .max_disappeared = TRACKER_MAX_DISAPPEARED,
        .line_y = LINE_Y_PX,
        .hysteresis = LINE_HYSTERESIS_PX,
        .invert_direction = LINE_INVERT_DIRECTION,
    };
    centroid_tracker_init(&tc);
    ESP_LOGI(TAG, "line y=%.0f +/-%.0f px, match %.0f px, drop after %d missed, %s",
             (double)LINE_Y_PX, (double)LINE_HYSTERESIS_PX, (double)TRACKER_MAX_MATCH_DIST_PX,
             TRACKER_MAX_DISAPPEARED, LINE_INVERT_DIRECTION ? "bottom->top = entry" : "top->bottom = entry");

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
    ct_point_t pts[VISION_MAX_DETECTIONS];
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

        if (infer_ok) centroid_tracker_update(pts, n);
        if (++frames == VISION_WARMUP_FRAMES) lock_auto_controls();

        int64_t now = now_us();
        if (prev_frame_us) {
            float inst = 1e6f / (float)(now - prev_frame_us);
            fps = fps == 0 ? inst : fps + VISION_FPS_SMOOTHING * (inst - fps);
        }
        prev_frame_us = now;
        s_last_frame_us = now;

        ct_counts_t c;
        centroid_tracker_get_counts(&c);
        portENTER_CRITICAL(&s_snap_lock);
        s_snap = (vision_snapshot_t){
            .healthy = s_model_ok && infer_ok,
            .entries = c.entries, .exits = c.exits, .occupancy = c.occupancy,
            .fps = fps, .inference_ms = infer_ms, .tracks = c.active_tracks, .frames = frames,
        };
        portEXIT_CRITICAL(&s_snap_lock);

        if (infer_ok && !budget_logged) {   /* EI arena is allocated on first inference */
            log_budget("after first inference");
            budget_logged = true;
        }
        if (now - last_log_us >= (int64_t)VISION_LOG_MS * 1000) {
            last_log_us = now;
            ESP_LOGI(TAG, "fps=%.1f infer=%lums tracks=%u in=%lu out=%lu occ=%lu healthy=%d",
                     (double)fps, (unsigned long)infer_ms, c.active_tracks, (unsigned long)c.entries,
                     (unsigned long)c.exits, (unsigned long)c.occupancy, s_model_ok && infer_ok);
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
