#include "gateway_discovery.h"
#include "config.h"

#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "gw_disc";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static char    s_beacon_ip[GW_IP_STR_LEN];   /* valid if s_beacon_valid */
static char    s_last_ip[GW_IP_STR_LEN];     /* last IP handed out, for RESOLVING */
static bool    s_beacon_valid;
static int64_t s_window_start_ms;            /* resolve window started here */
static uint32_t s_beacons, s_failures;

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void handle_beacon(const char *buf)
{
    cJSON *j = cJSON_Parse(buf);
    const cJSON *svc = cJSON_GetObjectItemCaseSensitive(j, "service");
    const cJSON *ip  = cJSON_GetObjectItemCaseSensitive(j, "ip");
    struct in_addr a;
    if (cJSON_IsString(svc) && strcmp(svc->valuestring, GW_SERVICE_NAME) == 0 &&
        cJSON_IsString(ip) && strlen(ip->valuestring) < GW_IP_STR_LEN &&
        inet_pton(AF_INET, ip->valuestring, &a) == 1) {
        char old[GW_IP_STR_LEN];
        bool was_valid;
        portENTER_CRITICAL(&s_lock);
        was_valid = s_beacon_valid;
        memcpy(old, s_beacon_ip, sizeof(old));
        strlcpy(s_beacon_ip, ip->valuestring, sizeof(s_beacon_ip));
        s_beacon_valid = true;
        s_beacons++;
        portEXIT_CRITICAL(&s_lock);
        if (!was_valid || strcmp(old, ip->valuestring) != 0) {
            ESP_LOGI(TAG, "gateway %s from beacon%s%s", ip->valuestring,
                     was_valid ? " (was " : "", was_valid ? old : "");
            if (was_valid) ESP_LOGI(TAG, "beacon IP changed: re-resolved");
        }
    } else {
        ESP_LOGD(TAG, "ignored datagram on %d: %.64s", GW_DISCOVERY_PORT, buf);
    }
    cJSON_Delete(j);
}

static void discovery_task(void *arg)
{
    int sock = -1;
    char buf[GW_BEACON_BUF];
    for (;;) {
        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
            if (sock < 0) {
                vTaskDelay(pdMS_TO_TICKS(UPLINK_RETRY_MS));
                continue;
            }
            int one = 1;
            setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            struct timeval tv = { .tv_sec = 0, .tv_usec = GW_DISCOVERY_RECV_TIMEOUT_MS * 1000 };
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(GW_DISCOVERY_PORT),
                                        .sin_addr.s_addr = htonl(INADDR_ANY) };
            if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
                ESP_LOGW(TAG, "bind %d failed: errno %d", GW_DISCOVERY_PORT, errno);
                close(sock);
                sock = -1;
                vTaskDelay(pdMS_TO_TICKS(UPLINK_RETRY_MS));
                continue;
            }
            ESP_LOGI(TAG, "listening for beacons on UDP %d", GW_DISCOVERY_PORT);
        }
        /* short receive timeout: never a busy wait, and the task stays responsive */
        int r = recvfrom(sock, buf, sizeof(buf) - 1, 0, NULL, NULL);
        if (r > 0) {
            buf[r] = '\0';
            handle_beacon(buf);
        }
    }
}

esp_err_t gateway_discovery_init(void)
{
    s_window_start_ms = now_ms();
    if (xTaskCreatePinnedToCore(discovery_task, "gw_disc", DISCOVERY_TASK_STACK, NULL,
                                DISCOVERY_TASK_PRIO, NULL, CORE_NET) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "init: beacon \"%s\" on %d, fallback %s after %d s",
             GW_SERVICE_NAME, GW_DISCOVERY_PORT, GW_FALLBACK_IP, GW_DISCOVERY_TIMEOUT_S);
    return ESP_OK;
}

esp_err_t gateway_discovery_get_ip(char out[GW_IP_STR_LEN], gw_ip_source_t *source)
{
    gw_ip_source_t src;
    bool timed_out = now_ms() - s_window_start_ms >= (int64_t)GW_DISCOVERY_TIMEOUT_S * 1000;
    portENTER_CRITICAL(&s_lock);
    if (s_beacon_valid) {
        src = GW_SRC_BEACON;
        strlcpy(out, s_beacon_ip, GW_IP_STR_LEN);
    } else if (timed_out) {
        src = GW_SRC_FALLBACK;
        strlcpy(out, GW_FALLBACK_IP, GW_IP_STR_LEN);
    } else if (s_last_ip[0]) {
        src = GW_SRC_RESOLVING;   /* keep sending to the last IP while re-resolving */
        strlcpy(out, s_last_ip, GW_IP_STR_LEN);
    } else {
        src = GW_SRC_NONE;
        out[0] = '\0';
    }
    if (out[0]) strlcpy(s_last_ip, out, sizeof(s_last_ip));
    portEXIT_CRITICAL(&s_lock);
    if (source) *source = src;
    return src == GW_SRC_NONE ? ESP_ERR_NOT_FOUND : ESP_OK;
}

void gateway_discovery_notify_failure(void)
{
    portENTER_CRITICAL(&s_lock);
    s_beacon_valid = false;
    s_failures++;
    portEXIT_CRITICAL(&s_lock);
    s_window_start_ms = now_ms();
    ESP_LOGW(TAG, "no gateway replies: re-resolving (failure #%lu), waiting up to %d s for a beacon",
             (unsigned long)s_failures, GW_DISCOVERY_TIMEOUT_S);
}
