#include "telemetry.h"
#include "config.h"
#include "mesh_net.h"
#include "ble_scanner.h"
#include "sensor_registry.h"
#include "camera_vision.h"

#include <stdio.h>
#include "esp_log.h"

static const char *TAG = "telemetry";
static uint32_t s_dropped_total;

size_t telemetry_build_report(char *buf, size_t len)
{
    /* never exceed the contract limit, whatever the caller's buffer is */
    size_t cap = len < CONTRACT_A_MAX_LEN + 1 ? len : CONTRACT_A_MAX_LEN + 1;
    const size_t tail = 2;   /* "}}" */

    int n = snprintf(buf, cap, "{\"v\":%d,\"id\":\"%s\",\"ble_count\":%u",
                     CONTRACT_A_VERSION, mesh_net_node_id(), ble_scanner_get_count());
    if (n < 0 || (size_t)n >= cap) return 0;

    /* "vision" only when healthy (R17); never dropped for size */
    vision_snapshot_t vs;
    camera_vision_get_snapshot(&vs);
    if (vs.healthy) {
        int w = snprintf(buf + n, cap - n, ",\"vision\":{\"entries\":%lu,\"exits\":%lu,\"occupancy\":%lu}",
                         (unsigned long)vs.entries, (unsigned long)vs.exits, (unsigned long)vs.occupancy);
        if (w < 0 || (size_t)(n + w) >= cap) return 0;
        n += w;
    }
    int w0 = snprintf(buf + n, cap - n, ",\"sensors\":{");
    if (w0 < 0 || (size_t)(n + w0) + tail >= cap) return 0;   /* mandatory part must always fit */
    n += w0;

    sensor_value_t v[TELEMETRY_MAX_VALUES];
    size_t count = sensor_registry_get_latest(v, TELEMETRY_MAX_VALUES);
    size_t dropped = 0;
    bool first = true;
    for (size_t i = 0; i < count; i++) {
        int w = snprintf(buf + n, cap - n, "%s\"%s\":%.6g", first ? "" : ",",
                         v[i].key, (double)v[i].value);
        if (w < 0 || (size_t)(n + w) + tail >= cap) {
            buf[n] = '\0';            /* undo the partial entry */
            dropped++;
            continue;
        }
        n += w;
        first = false;
    }
    buf[n++] = '}';
    buf[n++] = '}';
    buf[n] = '\0';

    if (dropped) {
        s_dropped_total += dropped;
        ESP_LOGW(TAG, "report over %d bytes: dropped %u sensor value(s) (total %lu)",
                 CONTRACT_A_MAX_LEN, (unsigned)dropped, (unsigned long)s_dropped_total);
    }
    return n;
}
