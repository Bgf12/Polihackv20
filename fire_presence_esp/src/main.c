/* Wiring only: init components, start tasks, connect mesh events to uplink. */
#include <string.h>
#include "config.h"
#include "mesh_net.h"
#include "ble_scanner.h"
#include "sensor_registry.h"
#include "sensor_table.h"
#include "telemetry.h"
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
    uplink_set_active(has_ip && mesh_net_is_root());
}

static void sensor_task(void *arg)
{
    sensor_table_register_all();
    for (;;) {
        sensor_registry_sample_all();
        vTaskDelay(pdMS_TO_TICKS(SENSOR_TICK_MS));
    }
}

static void report_task(void *arg)
{
    char buf[CONTRACT_A_MAX_LEN + 1];
    for (;;) {
        int jitter = (int)(esp_random() % (2 * REPORT_JITTER_MS + 1)) - REPORT_JITTER_MS;
        vTaskDelay(pdMS_TO_TICKS(REPORT_INTERVAL_MS + jitter));

        size_t n = telemetry_build_report(buf, sizeof(buf));
        if (n == 0) continue;
        esp_err_t err = mesh_net_send_to_root((const uint8_t *)buf, n);

        mesh_net_status_t st;
        mesh_net_get_status(&st);
        ESP_LOGI(TAG, "%s | layer=%d root=%d ip=%d rssi=%d routes=%d fail=%lu send=%s",
                 buf, st.layer, st.is_root, st.has_ip, st.parent_rssi, st.routing_table_size,
                 (unsigned long)st.send_fail, esp_err_to_name(err));
    }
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

    ESP_ERROR_CHECK(xTaskCreate(sensor_task, "sensors", SENSOR_TASK_STACK, NULL,
                                SENSOR_TASK_PRIO, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(report_task, "report", REPORT_TASK_STACK, NULL,
                                REPORT_TASK_PRIO, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "started %s", mesh_net_node_id());
}
