#include "capture_http.h"
#include "config.h"
#include "camera_vision.h"

#include <stdlib.h>
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lwip/sockets.h"

#if CAPTURE_HTTP_ENABLED
static const char *TAG = "capture_http";
static httpd_handle_t s_server;

static void peer_ip(httpd_req_t *req, char *out, size_t len)
{
    struct sockaddr_in6 a;
    socklen_t al = sizeof(a);
    out[0] = '\0';
    int fd = httpd_req_to_sockfd(req);
    if (getpeername(fd, (struct sockaddr *)&a, &al) != 0) return;
    if (a.sin6_family == AF_INET) {
        inet_ntoa_r(((struct sockaddr_in *)&a)->sin_addr, out, len);
    } else {   /* IPv4-mapped IPv6 */
        inet_ntoa_r(a.sin6_addr.un.u32_addr[3], out, len);
    }
}

static esp_err_t capture_get(httpd_req_t *req)
{
    char ip[16];
    peer_ip(req, ip, sizeof(ip));

    uint8_t *jpg = NULL;
    size_t len = 0;
    esp_err_t err = camera_vision_capture_jpeg(CAPTURE_TIMEOUT_MS, &jpg, &len);
    if (err != ESP_OK) {
        vision_snapshot_t v;
        camera_vision_get_snapshot(&v);
        ESP_LOGW(TAG, "picture for %s failed: %s (vision %s)", ip, esp_err_to_name(err),
                 camera_vision_state_name(v.state));
        char msg[96];
        snprintf(msg, sizeof(msg), "no picture: %s (vision state %s)\n", esp_err_to_name(err),
                 camera_vision_state_name(v.state));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_set_hdr(req, "Retry-After", "10");
        return httpd_resp_sendstr(req, msg);
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=\"capture.jpg\"");
    esp_err_t sent = httpd_resp_send(req, (const char *)jpg, len);
    free(jpg);   /* the picture exists only for this one reply */
    ESP_LOGI(TAG, "picture (%u bytes) sent to %s: %s", (unsigned)len, ip, esp_err_to_name(sent));
    return sent;
}
#endif

esp_err_t capture_http_start(void)
{
#if !CAPTURE_HTTP_ENABLED
    return ESP_ERR_NOT_SUPPORTED;   /* compiled out: no server code, no JPEG encoder */
#else
    if (s_server) return ESP_OK;   /* started once; it keeps running across IP changes */

    size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = CAPTURE_HTTP_PORT;
    cfg.ctrl_port = CAPTURE_HTTP_PORT + 32000;
    cfg.task_priority = CAPTURE_HTTP_TASK_PRIO;
    cfg.stack_size = CAPTURE_HTTP_TASK_STACK;
    cfg.core_id = CORE_NET;
    cfg.max_open_sockets = 2;          /* sockets and RAM are scarce; one viewer is enough */
    cfg.max_uri_handlers = 1;
    cfg.lru_purge_enable = true;
    cfg.send_wait_timeout = 10;        /* s; a stalled client cannot hold the server long */

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "server not started: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    const httpd_uri_t uri = { .uri = CAPTURE_HTTP_PATH, .method = HTTP_GET, .handler = capture_get };
    httpd_register_uri_handler(s_server, &uri);
    ESP_LOGI(TAG, "GET http://<this IP>:%d%s serves one picture per request (internal RAM used %d bytes)",
             CAPTURE_HTTP_PORT, CAPTURE_HTTP_PATH,
             (int)(before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    return ESP_OK;
#endif
}
