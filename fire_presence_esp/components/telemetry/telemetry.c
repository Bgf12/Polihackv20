#include "telemetry.h"
#include "config.h"
#include "mesh_net.h"
#include "ble_scanner.h"
#include "sensor_registry.h"
#include "camera_vision.h"
#include "hazard.h"
#include "panic_button.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "telemetry";
static uint32_t s_dropped_total;
static const char *s_last_hazard;   /* hazard of the last report built (NULL = omitted) */
/* the report task (evaluate) and the sensor task (preview) both use the
 * hazard latches; each call takes microseconds */
static portMUX_TYPE s_hz_lock = portMUX_INITIALIZER_UNLOCKED;

static bool same_hazard(const char *a, const char *b)
{
    return a == b || (a && b && strcmp(a, b) == 0);
}

bool telemetry_hazard_changed(void)
{
    sensor_value_t v[TELEMETRY_MAX_VALUES];
    size_t count = sensor_registry_get_latest(v, TELEMETRY_MAX_VALUES);
    taskENTER_CRITICAL(&s_hz_lock);
    const char *hz = hazard_preview(v, count);
    if (panic_button_active()) hz = PANIC_HAZARD_NAME;
    bool changed = hz && !same_hazard(hz, s_last_hazard);   /* omitted changes nothing at the gateway */
    taskEXIT_CRITICAL(&s_hz_lock);
    return changed;
}

static unsigned clamp_count(unsigned long v) { return v > REPORT_COUNT_MAX ? REPORT_COUNT_MAX : (unsigned)v; }

size_t telemetry_build_report(char *buf, size_t len)
{
    /* never exceed the limit, whatever the caller's buffer is */
    size_t cap = len < CONTRACT_A_MAX_LEN + 1 ? len : CONTRACT_A_MAX_LEN + 1;
    const char *id = mesh_net_node_id();
    unsigned ble = clamp_count(ble_scanner_get_count());

    /* people_count: no fake zero; omitted while the camera is unhealthy (R17) */
    bool have_people = false;
    unsigned people = 0;
#if PEOPLE_COUNT_SOURCE == PEOPLE_COUNT_SOURCE_BLE
    have_people = true;
    people = ble;
#else
    vision_snapshot_t vs;
    camera_vision_get_snapshot(&vs);
    have_people = vs.healthy;
    people = clamp_count(vs.occupancy);
#endif

    int n = snprintf(buf, cap, "{\"v\":%d,\"id\":\"%s\"", CONTRACT_A_VERSION, id);
    if (n < 0 || (size_t)n >= cap) return 0;
    int w = have_people ? snprintf(buf + n, cap - n, ",\"people_count\":%u", people) : 0;
    if (w < 0 || (size_t)(n + w) >= cap) return 0;
    n += w;
    w = snprintf(buf + n, cap - n, ",\"ble_count\":%u,\"sensors\":{", ble);
    if (w < 0 || (size_t)(n + w) >= cap) return 0;
    n += w;

    sensor_value_t v[TELEMETRY_MAX_VALUES];
    size_t count = sensor_registry_get_latest(v, TELEMETRY_MAX_VALUES);

    /* hazard (R18) from the same values the report carries; NULL = omit,
     * so the gateway keeps its last hazard */
    taskENTER_CRITICAL(&s_hz_lock);
    const char *hz = hazard_evaluate(v, count);   /* always run: keeps the rule latches current */
    if (panic_button_active()) hz = PANIC_HAZARD_NAME;   /* a pressed button outranks every rule */
    const char *prev = s_last_hazard;
    s_last_hazard = hz;
    taskEXIT_CRITICAL(&s_hz_lock);
    if (!same_hazard(hz, prev)) {   /* logged outside the lock */
        if (hz) ESP_LOGW(TAG, "hazard -> %s", hz);
        else    ESP_LOGW(TAG, "hazard omitted (a hazard sensor has no fresh reading)");
    }

    /* everything after the sensors, built first so its room is reserved:
     * sensor values are dropped for size, the hazard never is */
    char floor[16] = "";
    if (REPORT_FLOOR_ENABLED) snprintf(floor, sizeof(floor), ",\"floor\":%d", REPORT_FLOOR);
    char hazard[32] = "";
    if (hz) snprintf(hazard, sizeof(hazard), ",\"hazard\":\"%s\"", hz);
    char tail[128];
    int tl = snprintf(tail, sizeof(tail), "}%s%s,\"room_name\":\"%s\",\"online\":true}", floor, hazard, id);
    if (tl < 0 || (size_t)tl >= sizeof(tail) || (size_t)(n + tl) >= cap) return 0;
    size_t dropped = 0;
    bool first = true;
    for (size_t i = 0; i < count; i++) {
        w = snprintf(buf + n, cap - n, "%s\"%s\":%.6g", first ? "" : ",", v[i].key, (double)v[i].value);
        if (w < 0 || (size_t)(n + w + tl) >= cap) {
            buf[n] = '\0';            /* undo the partial entry */
            dropped++;
            continue;
        }
        n += w;
        first = false;
    }
    memcpy(buf + n, tail, tl + 1);
    n += tl;

    if (dropped) {
        s_dropped_total += dropped;
        ESP_LOGW(TAG, "report over %d bytes: dropped %u sensor value(s) (total %lu)",
                 CONTRACT_A_MAX_LEN, (unsigned)dropped, (unsigned long)s_dropped_total);
    }
    return n;
}
