/* Stage 2 + early uplink: nodes send contract A, root forwards to gateway.
 * (Stage 3 moves payload building into the telemetry component.) */
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "mesh_net.h"
#include "ble_scanner.h"
#include "uplink.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";
static volatile bool s_root_has_ip;

static void on_root_rx(const uint8_t mac[6], const uint8_t *data, size_t len)
{
    ESP_LOGD(TAG, "ROOT RX %02x:%02x:%02x: %.*s", mac[3], mac[4], mac[5], (int)len, (const char *)data);
    uplink_submit(data, len);
}

static void on_root_changed(bool is_root)
{
    ESP_LOGI(TAG, "root role: %s", is_root ? "ROOT" : "node");
    uplink_set_active(is_root && s_root_has_ip);
}

static void on_root_ip(bool has_ip)
{
    s_root_has_ip = has_ip;
    ESP_LOGI(TAG, "root uplink IP: %s", has_ip ? "up" : "down");
    uplink_set_active(has_ip && mesh_net_is_root());
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    const mesh_net_callbacks_t cb = {
        .on_root_rx = on_root_rx,
        .on_root_changed = on_root_changed,
        .on_root_ip = on_root_ip,
    };
    ESP_ERROR_CHECK(uplink_init());
    ESP_ERROR_CHECK(mesh_net_init(&cb));
    ESP_ERROR_CHECK(mesh_net_start());
    ESP_ERROR_CHECK(ble_scanner_init());
    ESP_ERROR_CHECK(ble_scanner_start());

    char msg[CONTRACT_A_MAX_LEN + 1];
    for (;;) {
        int jitter = (int)(esp_random() % (2 * REPORT_JITTER_MS + 1)) - REPORT_JITTER_MS;
        vTaskDelay(pdMS_TO_TICKS(REPORT_INTERVAL_MS + jitter));

        int n = snprintf(msg, sizeof(msg), "{\"v\":1,\"id\":\"%s\",\"ble_count\":%u,\"sensors\":{}}",
                         mesh_net_node_id(), ble_scanner_get_count());
        err = mesh_net_send_to_root((const uint8_t *)msg, n);

        mesh_net_status_t st;
        mesh_net_get_status(&st);
        ESP_LOGI(TAG, "%s | layer=%d root=%d ip=%d rssi=%d routes=%d fail=%lu send=%s",
                 msg, st.layer, st.is_root, st.has_ip, st.parent_rssi, st.routing_table_size,
                 (unsigned long)st.send_fail, esp_err_to_name(err));
    }
}
