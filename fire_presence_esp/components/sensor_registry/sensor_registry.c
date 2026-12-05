#include "sensor_registry.h"
#include "config.h"

#include <math.h>
#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "sensor_reg";

typedef struct {
    const sensor_driver_t *drv;
    bool           init_ok;
    bool           healthy;
    uint32_t       fails;          /* consecutive */
    int64_t        next_due_ms;
    int64_t        last_ok_ms;
    size_t         n;
    sensor_value_t values[SENSOR_MAX_VALUES];
} slot_t;

static slot_t s_slots[SENSOR_MAX_SENSORS];
static size_t s_count;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

esp_err_t sensor_registry_register(const sensor_driver_t *drv)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    if (!drv || !drv->read || !drv->name || drv->interval_ms == 0) return ESP_ERR_INVALID_ARG;
    if (s_count >= SENSOR_MAX_SENSORS) {
        ESP_LOGW(TAG, "registry full, %s not added", drv->name);
        return ESP_ERR_NO_MEM;
    }
    slot_t *s = &s_slots[s_count];
    memset(s, 0, sizeof(*s));
    s->drv = drv;
    esp_err_t err = drv->init ? drv->init() : ESP_OK;
    s->init_ok = (err == ESP_OK);
    if (!s->init_ok) {
        ESP_LOGW(TAG, "%s: init failed (%s), will be omitted", drv->name, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "%s: registered, interval %lu ms", drv->name, (unsigned long)drv->interval_ms);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_count++;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

void sensor_registry_sample_all(void)
{
    if (!s_lock) return;
    for (size_t i = 0; i < s_count; i++) {
        slot_t *s = &s_slots[i];
        int64_t now = now_ms();
        if (!s->init_ok || now < s->next_due_ms) continue;
        s->next_due_ms = now + s->drv->interval_ms;

        /* read outside the lock: a slow sensor never blocks get_latest() */
        sensor_value_t tmp[SENSOR_MAX_VALUES];
        size_t n = 0;
        esp_err_t err = s->drv->read(tmp, SENSOR_MAX_VALUES, &n);
        if (err == ESP_OK) {
            size_t k = 0;   /* keep only finite values with a key */
            for (size_t j = 0; j < n && j < SENSOR_MAX_VALUES; j++) {
                if (tmp[j].key && isfinite(tmp[j].value)) tmp[k++] = tmp[j];
            }
            n = k;
            if (n == 0) err = ESP_ERR_INVALID_RESPONSE;
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool was = s->healthy;
        if (err == ESP_OK) {
            memcpy(s->values, tmp, n * sizeof(tmp[0]));
            s->n = n;
            s->last_ok_ms = now_ms();
            s->fails = 0;
            s->healthy = true;
        } else {
            s->fails++;
            if (s->fails >= SENSOR_FAILS_UNHEALTHY) s->healthy = false;
        }
        bool is = s->healthy;
        uint32_t fails = s->fails;
        xSemaphoreGive(s_lock);

        if (err != ESP_OK) {
            ESP_LOGD(TAG, "%s: read failed (%s), %lu in a row", s->drv->name,
                     esp_err_to_name(err), (unsigned long)fails);
        }
        if (was != is) ESP_LOGW(TAG, "%s: %s", s->drv->name, is ? "healthy" : "UNHEALTHY");
    }
}

size_t sensor_registry_get_latest(sensor_value_t *out, size_t max)
{
    if (!s_lock) return 0;
    size_t w = 0;
    int64_t now = now_ms();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < s_count; i++) {
        const slot_t *s = &s_slots[i];
        int64_t stale_ms = (int64_t)s->drv->interval_ms * SENSOR_STALE_FACTOR;
        if (!s->healthy || now - s->last_ok_ms > stale_ms) continue;   /* R8: omit */
        for (size_t j = 0; j < s->n && w < max; j++) out[w++] = s->values[j];
    }
    xSemaphoreGive(s_lock);
    return w;
}
