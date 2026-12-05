#include "debug_http.h"
#include "config.h"
#include "camera_vision.h"

#include <stdlib.h>
#include "esp_log.h"
#include "esp_http_server.h"

static const char *TAG = "debug_http";

static esp_err_t capture_get(httpd_req_t *req)
{
    uint8_t *jpg = NULL;
    size_t len = 0;
    esp_err_t err = camera_vision_capture_jpeg(&jpg, &len, DEBUG_CAPTURE_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "capture failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "camera not available\n");
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    err = httpd_resp_send(req, (const char *)jpg, len);
    ESP_LOGI(TAG, "served /capture: %u bytes", (unsigned)len);
    free(jpg);
    return err;
}

esp_err_t debug_http_start(void)
{
    if (!DEBUG_CAPTURE_HTTP_ENABLED) return ESP_OK;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = DEBUG_HTTP_PORT;
    cfg.stack_size = DEBUG_HTTP_TASK_STACK;
    cfg.task_priority = DEBUG_HTTP_TASK_PRIO;
    cfg.core_id = CORE_NET;
    cfg.max_open_sockets = 2;
    httpd_handle_t h = NULL;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }
    static const httpd_uri_t uri = { .uri = "/capture", .method = HTTP_GET, .handler = capture_get };
    httpd_register_uri_handler(h, &uri);
    ESP_LOGW(TAG, "DEBUG image capture ON: GET http://<root IP>:%d/capture (frames leave the device)",
             DEBUG_HTTP_PORT);
    return ESP_OK;
}
