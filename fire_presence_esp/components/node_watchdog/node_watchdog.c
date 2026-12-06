#include "node_watchdog.h"
#include "config.h"
#include "mesh_net.h"

#include <stdint.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "watchdog";

/* Survive a software restart or a crash (not a power cycle): lets the
 * next boot say why it restarted, and keeps the back-off count. */
#define WD_MAGIC 0x57444F47u   /* "WDOG": RTC contents valid */
RTC_NOINIT_ATTR static uint32_t s_magic;
RTC_NOINIT_ATTR static uint32_t s_restarts;       /* consecutive no-data restarts */
RTC_NOINIT_ATTR static uint32_t s_last_was_nodata;

static int64_t  s_last_sent_us;
static uint32_t s_limit_s;

static const char *reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "power on";
    case ESP_RST_EXT:      return "reset pin";
    case ESP_RST_SW:       return "software restart";
    case ESP_RST_PANIC:    return "crash (panic)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog (hang with interrupts off)";
    case ESP_RST_TASK_WDT: return "task watchdog (a task hung)";
    case ESP_RST_WDT:      return "other watchdog";
    case ESP_RST_BROWNOUT: return "brownout (supply voltage dropped)";
    case ESP_RST_DEEPSLEEP:return "deep sleep";
    default:               return "unknown";
    }
}

static uint32_t limit_for(uint32_t restarts)
{
    uint32_t s = NODE_WD_NO_SEND_S;
    for (uint32_t i = 0; i < restarts && s < NODE_WD_BACKOFF_MAX_S; i++) s *= 2;
    return s < NODE_WD_BACKOFF_MAX_S ? s : NODE_WD_BACKOFF_MAX_S;
}

void node_watchdog_init(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    bool rtc_valid = s_magic == WD_MAGIC && r != ESP_RST_POWERON && r != ESP_RST_BROWNOUT;
    bool was_nodata = rtc_valid && r == ESP_RST_SW && s_last_was_nodata;
    if (!was_nodata) s_restarts = 0;   /* back-off only grows over consecutive no-data restarts */
    s_magic = WD_MAGIC;
    s_last_was_nodata = 0;

    s_limit_s = limit_for(s_restarts);
    s_last_sent_us = esp_timer_get_time();   /* the boot gets the full limit to join the mesh */
    if (was_nodata) {
        ESP_LOGW(TAG, "previous run ended: no-data watchdog (consecutive restart %lu); "
                 "limit now %lu s", (unsigned long)s_restarts, (unsigned long)s_limit_s);
    } else if (r == ESP_RST_POWERON) {
        ESP_LOGI(TAG, "boot: %s; no-data limit %lu s", reason_name(r), (unsigned long)s_limit_s);
    } else {
        ESP_LOGW(TAG, "previous run ended: %s; no-data limit %lu s", reason_name(r),
                 (unsigned long)s_limit_s);
    }
}

void node_watchdog_subscribe(void)
{
    esp_err_t err = esp_task_wdt_add(NULL);
    if (err != ESP_OK) ESP_LOGW(TAG, "task watchdog subscribe failed: %s", esp_err_to_name(err));
}

void node_watchdog_feed(void) { esp_task_wdt_reset(); }

void node_watchdog_data_sent(void)
{
    s_last_sent_us = esp_timer_get_time();
    if (s_restarts) {   /* working again: back to the normal limit */
        ESP_LOGI(TAG, "data flowing again after %lu watchdog restart(s)", (unsigned long)s_restarts);
        s_restarts = 0;
        s_limit_s = NODE_WD_NO_SEND_S;
    }
}

void node_watchdog_check(void)
{
    if (!NODE_WD_ENABLED) return;
    int64_t silent_ms = (esp_timer_get_time() - s_last_sent_us) / 1000;
    if (silent_ms < (int64_t)s_limit_s * 1000) return;

    mesh_net_status_t st;
    mesh_net_get_status(&st);
    ESP_LOGE(TAG, "no data sent for %lld s (limit %lu s): root=%d ip=%d parent=%d layer=%d "
             "send ok=%lu fail=%lu -> restarting", (long long)(silent_ms / 1000),
             (unsigned long)s_limit_s, st.is_root, st.has_ip, st.connected, st.layer,
             (unsigned long)st.send_ok, (unsigned long)st.send_fail);
    s_restarts++;
    s_last_was_nodata = 1;
    s_magic = WD_MAGIC;
    vTaskDelay(pdMS_TO_TICKS(100));   /* let the log line out */
    esp_restart();
}
