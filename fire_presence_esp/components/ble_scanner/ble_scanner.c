#include "ble_scanner.h"
#include "config.h"

#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

static const char *TAG = "ble_scanner";

typedef struct {
    ble_addr_t addr;       /* type + 6 bytes; RAM only */
    int64_t    last_ms;    /* 0 = free slot */
} ble_entry_t;

static ble_entry_t s_table[BLE_TABLE_SIZE];
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static uint8_t s_own_addr_type;
static volatile bool s_want_scan;
static uint32_t s_evictions;

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void table_seen(const ble_addr_t *addr)
{
    int64_t now = now_ms();
    int64_t expiry = (int64_t)BLE_EXPIRY_S * 1000;
    int free_idx = -1, oldest_idx = 0;
    bool evict = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < BLE_TABLE_SIZE; i++) {
        ble_entry_t *e = &s_table[i];
        if (e->last_ms != 0 && ble_addr_cmp(&e->addr, addr) == 0) {
            e->last_ms = now;
            xSemaphoreGive(s_lock);
            return;
        }
        if (free_idx < 0 && (e->last_ms == 0 || now - e->last_ms >= expiry)) {
            free_idx = i;
        }
        if (e->last_ms < s_table[oldest_idx].last_ms) {
            oldest_idx = i;
        }
    }
    if (free_idx < 0) {          /* table full: evict oldest (R2) */
        free_idx = oldest_idx;
        evict = true;
        s_evictions++;
    }
    s_table[free_idx].addr = *addr;
    s_table[free_idx].last_ms = now;
    uint32_t ev = s_evictions;
    xSemaphoreGive(s_lock);

    if (evict && (ev == 1 || ev % BLE_EVICT_LOG_EVERY == 0)) {
        ESP_LOGW(TAG, "table full (%d), evicted oldest (total evictions %lu)",
                 BLE_TABLE_SIZE, (unsigned long)ev);
    }
}

uint16_t ble_scanner_get_count(void)
{
    if (!s_lock) return 0;
    int64_t now = now_ms();
    int64_t expiry = (int64_t)BLE_EXPIRY_S * 1000;
    uint16_t n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < BLE_TABLE_SIZE; i++) {
        if (s_table[i].last_ms != 0 && now - s_table[i].last_ms < expiry) n++;
    }
    xSemaphoreGive(s_lock);
    return n;
}

static int gap_event(struct ble_gap_event *ev, void *arg);

static void scan_begin(void)
{
    struct ble_gap_disc_params p = {
        .itvl = BLE_MS_TO_UNITS(BLE_SCAN_INTERVAL_MS),
        .window = BLE_MS_TO_UNITS(BLE_SCAN_WINDOW_MS),
        .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
        .limited = 0,
        .passive = 1,             /* observer: no scan requests */
        .filter_duplicates = 0,   /* need every report to refresh last-seen */
    };
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "ble_gap_disc failed rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "passive scan running (window %d ms / interval %d ms)",
                 BLE_SCAN_WINDOW_MS, BLE_SCAN_INTERVAL_MS);
    }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        if (ev->disc.rssi > BLE_RSSI_MIN_DBM) table_seen(&ev->disc.addr);   /* weaker: ignored */
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:   /* e.g. stopped by the stack: restart */
        ESP_LOGI(TAG, "scan complete (reason %d), restarting", ev->disc_complete.reason);
        if (s_want_scan) scan_begin();
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGW(TAG, "addr type infer failed rc=%d", rc);
        return;
    }
    if (s_want_scan) scan_begin();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason %d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();            /* returns only on nimble_port_stop() */
    nimble_port_freertos_deinit();
}

esp_err_t ble_scanner_init(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    memset(s_table, 0, sizeof(s_table));

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ESP_LOGI(TAG, "init: table %d entries, TTL %d s, RSSI > %d dBm", BLE_TABLE_SIZE, BLE_EXPIRY_S, BLE_RSSI_MIN_DBM);
    return ESP_OK;
}

esp_err_t ble_scanner_start(void)
{
    s_want_scan = true;
    nimble_port_freertos_init(host_task);   /* on_sync starts the scan */
    return ESP_OK;
}
