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
#include "capture_http.h"
#include "capture_relay.h"
#include "node_watchdog.h"
#include "panic_button.h"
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
    if (capture_relay_is_msg(data, len)) {   /* R20 picture chunk, not a report */
        capture_relay_on_root_rx(mac, data, len);
        return;
    }
    ESP_LOGD(TAG, "ROOT RX %02x:%02x:%02x: %.*s", mac[3], mac[4], mac[5], (int)len, (const char *)data);
    uplink_submit(data, len);
}

/* non-root: messages from the root (today only R20 picture requests) */
static void on_node_rx(const uint8_t mac[6], const uint8_t *data, size_t len)
{
    capture_relay_on_node_rx(mac, data, len);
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
    node_watchdog_subscribe();   /* a hung sensor read resets the chip */
    TickType_t last_urgent = 0;
    for (;;) {
        node_watchdog_feed();
        sensor_registry_sample_all();
        /* R24: a hazard change goes out now, not at the next report period.
         * Level-checked every tick, so a wake inside the min gap is not lost,
         * only delayed */
        if (HAZARD_URGENT_ENABLED && s_report_task && telemetry_hazard_changed() &&
            xTaskGetTickCount() - last_urgent >= pdMS_TO_TICKS(HAZARD_URGENT_MIN_GAP_MS)) {
            last_urgent = xTaskGetTickCount();
            xTaskNotifyGive(s_report_task);
        }
        vTaskDelay(pdMS_TO_TICKS(SENSOR_TICK_MS));
    }
}

/* panic button press (esp_timer task): wake the report task so PANIC goes out now */
static void on_panic_press(void)
{
    if (s_report_task) xTaskNotifyGive(s_report_task);
}

static void report_task(void *arg)
{
    char buf[CONTRACT_A_MAX_LEN + 1];
    bool was_root = false;
    uint32_t last_dgrams = 0;
    node_watchdog_subscribe();
    for (;;) {
        int jitter = (int)(esp_random() % (2 * REPORT_JITTER_MS + 1)) - REPORT_JITTER_MS;
        /* sleep one period, or less when a hazard change (R24) or the panic
         * button wakes us: the hazard goes out at once */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(REPORT_INTERVAL_MS + jitter));
        node_watchdog_feed();

        /* R21 no-data watchdog. A role change is a fresh start: a new root
         * gets the full limit to get its IP and reach the gateway */
        bool root = mesh_net_is_root();
        if (root != was_root) {
            node_watchdog_data_sent();
            was_root = root;
        }
        if (root) {
            uint32_t d = uplink_datagrams_sent();
            if (d != last_dgrams || !NODE_WD_ROOT_NEEDS_UPLINK) node_watchdog_data_sent();
            last_dgrams = d;
        }
        mesh_net_check_health(); /* R22: recover a stuck mesh link without rebooting */
        node_watchdog_check();   /* last resort: restarts if nothing was sent for too long */

        /* BLE learning (R19): only a healthy camera seeing nobody means "empty" */
        vision_snapshot_t vs;
        camera_vision_get_snapshot(&vs);
        ble_scanner_set_room_empty(vs.healthy && vs.occupancy == 0);

        /* R20: the picture server needs a LAN IP, which only the root has.
         * Started here, not in the IP event, to keep it off the small event
         * loop stack; starts once, then this call does nothing */
        if (CAPTURE_HTTP_ENABLED && s_root_has_ip && mesh_net_is_root()) capture_http_start();

        size_t n = telemetry_build_report(buf, sizeof(buf));
        if (n == 0) continue;
        esp_err_t err = mesh_net_send_to_root((const uint8_t *)buf, n);
        if (err == ESP_OK && !root) node_watchdog_data_sent();   /* accepted by the parent */
        ESP_LOGI(TAG, "report %s send=%s", buf, esp_err_to_name(err));
    }
}

static void log_diagnostics(void)
{
    mesh_net_status_t st;
    mesh_net_get_status(&st);
    ESP_LOGI(TAG, "diag heap free=%u min=%u largest=%u | psram free=%u min=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    ESP_LOGI(TAG, "diag mesh layer=%d root=%d ip=%d parent_rssi=%d routes=%d send ok=%lu fail=%lu "
             "upstream pending=%d flushed=%lu reconnects=%lu mesh restarts=%lu",
             st.layer, st.is_root, st.has_ip, st.parent_rssi, st.routing_table_size,
             (unsigned long)st.send_ok, (unsigned long)st.send_fail,
             st.upstream_pending, (unsigned long)st.flushed,
             (unsigned long)st.reconnects, (unsigned long)st.restarts);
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
        ble_scanner_stats_t b;
        ble_scanner_get_stats(&b);
        /* per-class BLE counts, for debugging the filter (R19) */
        char ble[224];
        snprintf(ble, sizeof(ble),
                 "\"ble\":{\"personal\":%u,\"computer\":%u,\"unknown\":%u,\"learned\":%u,"
                 "\"fixture\":%u,\"accessory\":%u,\"tag\":%u,\"total\":%u,"
                 "\"known_fixtures\":%u,\"learning\":%s}",
                 b.personal, b.computer, b.unknown, b.learned, b.fixture, b.accessory, b.tag,
                 b.total, b.learned_addrs + b.learned_fps, b.learning ? "true" : "false");
        if (v.healthy) {
            printf("{\"occupancy\":%lu,\"ble_count\":%u,%s,\"inference_ms\":%lu,\"vision_age_ms\":%lu,"
                   "\"frames\":%lu,\"heap\":%u}\n",
                   (unsigned long)v.occupancy, b.counted, ble,
                   (unsigned long)v.inference_ms, (unsigned long)v.age_ms, (unsigned long)v.frames,
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        } else {   /* no fake zeros: vision fields omitted when unhealthy; say why instead */
            printf("{\"vision\":\"unhealthy\",\"vision_state\":\"%s\",\"state_ms\":%lu,"
                   "\"vision_detail\":\"%s\",\"ble_count\":%u,%s,\"heap\":%u}\n",
                   camera_vision_state_name(v.state), (unsigned long)v.state_ms, v.detail,
                   b.counted, ble, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
        if (++ticks * SERIAL_JSON_PERIOD_MS >= DIAG_LOG_PERIOD_MS) {
            ticks = 0;
            log_diagnostics();
        }
    }
}

static void start_task(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio,
                       TaskHandle_t *out)
{
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(fn, name, stack, NULL, prio, out, CORE_NET) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}

void app_main(void)
{
    node_watchdog_init();   /* first: say why the previous run ended (crash, watchdog, ...) */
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

    /* Camera first: its DMA wants internal RAM before Wi-Fi takes its share.
     * Failure is not fatal (R17): BLE and mesh keep running. */
    bool cam_ok = camera_vision_init() == ESP_OK;
    if (!cam_ok) ESP_LOGW(TAG, "vision unavailable: running BLE + mesh only");

    const mesh_net_callbacks_t cb = {
        .on_root_rx = on_root_rx,
        .on_root_changed = on_root_changed,
        .on_root_ip = on_root_ip,
        .on_node_rx = on_node_rx,
    };
    ESP_ERROR_CHECK(uplink_init());
    ESP_ERROR_CHECK(mesh_net_init(&cb));
    ESP_ERROR_CHECK(mesh_net_start());
    ESP_ERROR_CHECK(ble_scanner_init());
    ESP_ERROR_CHECK(ble_scanner_start());
    ESP_LOGI(TAG, "internal RAM after mesh + BLE init: free %u, largest block %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    /* Model load only now: it must never compete with Wi-Fi/BLE init for
     * internal RAM (that race made the BLE controller init fail). */
    if (cam_ok && camera_vision_start() != ESP_OK) ESP_LOGW(TAG, "vision task not started");

    start_task(sensor_task, "sensors", SENSOR_TASK_STACK, SENSOR_TASK_PRIO, &s_sensor_task);
    start_task(report_task, "report", REPORT_TASK_STACK, REPORT_TASK_PRIO, &s_report_task);
    esp_err_t perr = panic_button_init(on_panic_press);
    if (perr != ESP_OK && perr != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "panic button not started: %s", esp_err_to_name(perr));
    }
    start_task(serial_json_task, "serial_json", SERIAL_JSON_TASK_STACK, SERIAL_JSON_TASK_PRIO, &s_serial_task);
    ESP_LOGI(TAG, "started %s", mesh_net_node_id());
}
