/* Wiring only: init components, start pinned tasks, connect mesh events to uplink. */
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "mesh_net.h"
#include "ble_scanner.h"
#include "camera_vision.h"
#include "sensor_registry.h"
#include "sensor_table.h"
#include "telemetry.h"
#include "uplink.h"
#include "gateway_discovery.h"
#include "debug_http.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";
static volatile bool s_root_has_ip;
static TaskHandle_t s_report_task, s_sensor_task, s_serial_task;

/* ---------- mesh callbacks ---------- */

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

/* ---------- tasks (all core 0; vision runs on core 1) ---------- */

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
        ESP_LOGI(TAG, "report %s send=%s", buf, esp_err_to_name(err));
    }
}

static void log_diagnostics(void)
{
    mesh_net_status_t st;
    mesh_net_get_status(&st);
    ESP_LOGI(TAG, "diag heap free=%u min=%u | psram free=%u min=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    ESP_LOGI(TAG, "diag mesh layer=%d root=%d ip=%d parent_rssi=%d routes=%d send ok=%lu fail=%lu",
             st.layer, st.is_root, st.has_ip, st.parent_rssi, st.routing_table_size,
             (unsigned long)st.send_ok, (unsigned long)st.send_fail);
    ESP_LOGI(TAG, "diag stack free (bytes): report=%u sensors=%u serial_json=%u",
             (unsigned)uxTaskGetStackHighWaterMark(s_report_task),
             (unsigned)uxTaskGetStackHighWaterMark(s_sensor_task),
             (unsigned)uxTaskGetStackHighWaterMark(s_serial_task));
}

/* Lowest priority: the only task that may wait on the USB console, so a slow
 * or absent host never stalls capture, mesh or BLE. */
static void serial_json_task(void *arg)
{
    TickType_t last = xTaskGetTickCount();
    uint32_t ticks = 0;
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(SERIAL_JSON_PERIOD_MS));
        vision_snapshot_t v;
        camera_vision_get_snapshot(&v);
        if (v.healthy) {
            printf("{\"people\":%lu,\"ble_count\":%u,"
                   "\"fps\":%.1f,\"inference_ms\":%lu,\"heap\":%u}\n",
                   (unsigned long)v.people,
                   ble_scanner_get_count(), (double)v.fps, (unsigned long)v.inference_ms,
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        } else {   /* no fake zeros: vision fields omitted when unhealthy */
            printf("{\"vision\":\"unhealthy\",\"ble_count\":%u,\"fps\":%.1f,\"heap\":%u}\n",
                   ble_scanner_get_count(), (double)v.fps,
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
        if (++ticks * SERIAL_JSON_PERIOD_MS >= DIAG_LOG_PERIOD_MS) {
            ticks = 0;
            log_diagnostics();
        }
    }
}

/* internal RAM is the scarce resource: log it at every boot step */
static void log_mem(const char *step)
{
    ESP_LOGI(TAG, "mem %-14s internal free %6u largest %6u | psram free %7u",
             step,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void start_task(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio,
                       TaskHandle_t *out)
{
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(fn, name, stack, NULL, prio, out, CORE_NET) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* PSRAM report at boot; vision decides on its own whether it can run */
    if (esp_psram_is_initialized()) {
        ESP_LOGI(TAG, "PSRAM %u bytes, free %u", (unsigned)esp_psram_get_size(),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    } else {
        ESP_LOGW(TAG, "PSRAM not found");
    }

    log_mem("boot");

    const mesh_net_callbacks_t cb = {
        .on_root_rx = on_root_rx,
        .on_root_changed = on_root_changed,
        .on_root_ip = on_root_ip,
    };
    ESP_ERROR_CHECK(uplink_init());
    ESP_ERROR_CHECK(mesh_net_init(&cb));
    ESP_ERROR_CHECK(mesh_net_start());
    log_mem("after mesh");
    ESP_ERROR_CHECK(gateway_discovery_init());   /* needs lwIP, started by mesh_net_init */
    ESP_ERROR_CHECK(ble_scanner_init());
    ESP_ERROR_CHECK(ble_scanner_start());
    log_mem("after ble");

    start_task(sensor_task, "sensors", SENSOR_TASK_STACK, SENSOR_TASK_PRIO, &s_sensor_task);
    start_task(report_task, "report", REPORT_TASK_STACK, REPORT_TASK_PRIO, &s_report_task);
    start_task(serial_json_task, "serial_json", SERIAL_JSON_TASK_STACK, SERIAL_JSON_TASK_PRIO, &s_serial_task);
    log_mem("after tasks");

    /* Vision LAST: it is optional (R17). Mesh, BLE and reporting get their
     * internal RAM first; if the camera or model then cannot get memory,
     * vision stays off instead of the node boot-looping. */
    if (camera_vision_init() == ESP_OK && camera_vision_start() == ESP_OK) {
        log_mem("after vision");
        debug_http_start();   /* no-op unless DEBUG_CAPTURE_HTTP_ENABLED */
    } else {
        ESP_LOGW(TAG, "vision unavailable: running BLE + mesh only");
        log_mem("vision failed");
    }
    ESP_LOGI(TAG, "started %s", mesh_net_node_id());
}
