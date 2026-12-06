#include "ble_scanner.h"
#include "config.h"
#include "ble_filter.h"

#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

static const char *TAG = "ble_scanner";

#define STR_(x) #x
#define STR(x)  STR_(x)

static ble_filter_t *s_f;           /* device table + learned fixtures (PSRAM) */
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static uint8_t s_own_addr_type;
static volatile bool s_want_scan;

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void on_advert(const struct ble_gap_disc_desc *d)
{
    if (!s_f) return;
    uint32_t now = now_ms();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool evicted = ble_filter_seen(s_f, d->addr.type, d->addr.val, d->event_type,
                                   d->data, d->length_data, d->rssi, now);
    uint32_t ev = s_f->evictions;
    xSemaphoreGive(s_lock);
    if (evicted && (ev == 1 || ev % BLE_EVICT_LOG_EVERY == 0)) {
        ESP_LOGW(TAG, "table full (%d), evicted oldest (total evictions %lu)",
                 BLE_TABLE_SIZE, (unsigned long)ev);
    }
}

void ble_scanner_get_stats(ble_scanner_stats_t *out)
{
    if (!s_f) { memset(out, 0, sizeof(*out)); return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ble_filter_stats(s_f, now_ms(), out);
    xSemaphoreGive(s_lock);
}

uint16_t ble_scanner_get_count(void)
{
    ble_scanner_stats_t st;
    ble_scanner_get_stats(&st);
    return st.counted;
}

void ble_scanner_set_room_empty(bool empty)
{
    if (!s_f) return;
    uint32_t now = now_ms();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was = s_f->empty;
    ble_filter_set_room_empty(s_f, empty, now);
    uint32_t cam = s_f->learned_camera, stat = s_f->learned_stationary;
    xSemaphoreGive(s_lock);
    if (was != empty) {
        ESP_LOGI(TAG, "room %s (camera); fixtures learned so far: camera %lu, stationary %lu",
                 empty ? "empty: learning after " STR(BLE_LEARN_EMPTY_S) " s" : "occupied: learning paused",
                 (unsigned long)cam, (unsigned long)stat);
    }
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
        if (ev->disc.rssi > BLE_RSSI_MIN_DBM) on_advert(&ev->disc);   /* weaker: ignored */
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
    /* the table is ~10 KB: PSRAM keeps it out of scarce internal RAM. Only
     * the NimBLE host and normal tasks touch it, never an ISR */
    if (BLE_TABLE_IN_PSRAM) s_f = heap_caps_calloc(1, sizeof(*s_f), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_f) s_f = heap_caps_calloc(1, sizeof(*s_f), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_f) {
        ESP_LOGE(TAG, "no memory for the device table (%u bytes)", (unsigned)sizeof(*s_f));
        return ESP_ERR_NO_MEM;
    }
    ble_filter_init(s_f);
    ESP_LOGI(TAG, "filter: table %u bytes in %s; count unknown=%d computers=%d accessories=%d tags=%d; "
             "learn empty %d s, stationary %d s, forget %d s%s",
             (unsigned)sizeof(*s_f), esp_ptr_external_ram(s_f) ? "PSRAM" : "internal RAM",
             BLE_COUNT_UNKNOWN, BLE_COUNT_COMPUTERS, BLE_COUNT_ACCESSORIES, BLE_COUNT_TAGS,
             BLE_LEARN_EMPTY_S, BLE_LEARN_STATIONARY_S, BLE_LEARN_FORGET_S,
             BLE_LEARN_DEMO ? " (DEMO times)" : "");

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
