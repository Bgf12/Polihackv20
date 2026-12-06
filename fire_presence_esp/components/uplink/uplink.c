#include "uplink.h"
#include "config.h"

#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdarg.h>
#include <fcntl.h>
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "uplink";

typedef struct {
    uint16_t len;
    char     data[CONTRACT_A_MAX_LEN + 1];
} uplink_msg_t;

static QueueHandle_t s_q;
static volatile bool s_active;
static int s_sock = -1;

static char    s_batch[UPLINK_DGRAM_TARGET + 2];
static size_t  s_batch_len;
static int     s_batch_rooms;
static int64_t s_batch_start_ms;

static uint32_t s_dgrams_sent, s_send_err, s_dropped, s_bad_msgs;
static uint32_t s_replies_ok, s_replies_err;
static int64_t  s_last_stats_ms;

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---------- node report -> gateway room object (v6: same format) ---------- */

/* sensor keys: [A-Za-z0-9_], 1..UPLINK_MAX_KEY_LEN */
static bool valid_key(const char *k)
{
    size_t n = strlen(k);
    if (n == 0 || n > UPLINK_MAX_KEY_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if (!(isalnum((unsigned char)k[i]) || k[i] == '_')) return false;
    }
    return true;
}

/* "node-" + exactly 6 hex digits, as mesh_net builds it (gateway: id -> room_id) */
static bool valid_node_id(const char *id)
{
    size_t plen = strlen(NODE_ID_PREFIX);
    if (strncmp(id, NODE_ID_PREFIX, plen) != 0 || strlen(id) != plen + 6) return false;
    for (size_t i = plen; i < plen + 6; i++) {
        if (!isxdigit((unsigned char)id[i])) return false;
    }
    return true;
}

/* 1..max bytes, no control characters, quotes or backslashes (no escaping needed) */
static bool safe_text(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n == 0 || n > max) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f || c == '"' || c == '\\') return false;
    }
    return true;
}

/* non-negative integer, clamped to the gateway range */
static bool get_count(const cJSON *root, const char *key, unsigned *out)
{
    const cJSON *j = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsNumber(j) || j->valuedouble < 0) return false;
    *out = j->valuedouble > REPORT_COUNT_MAX ? REPORT_COUNT_MAX : (unsigned)j->valuedouble;
    return true;
}

/* snprintf that only advances *n when the whole piece fits */
static bool append(char *out, size_t cap, int *n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)(*n + w) >= cap) {
        out[*n] = '\0';
        return false;
    }
    *n += w;
    return true;
}

/* Checks one node report and re-emits only the keys the gateway knows, so a
 * malformed or oversized mesh message never reaches the gateway. id and
 * ble_count are required; the other keys pass through only when valid.
 * Returns bytes written into out, or 0 if the message is unusable.
 * *alarm: the report carries an active hazard (R24: forward without waiting). */
/* The gateway treats these as "no hazard" (case ignored); anything else
 * blocks the room. */
static bool hazard_is_alarm(const char *h)
{
    static const char *const clear[] = { "", "NONE", "OK", "CLEAR", "SAFE", "FALSE", "NULL" };
    for (size_t i = 0; i < sizeof(clear) / sizeof(clear[0]); i++) {
        if (strcasecmp(h, clear[i]) == 0) return false;
    }
    return true;
}

static int normalize_room(const char *json, size_t len, char *out, size_t cap, bool *alarm)
{
    *alarm = false;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return 0;

    int n = 0;
    unsigned ble, people;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (!cJSON_IsString(id) || !valid_node_id(id->valuestring) || !get_count(root, "ble_count", &ble)) {
        goto done;
    }
    bool ok = append(out, cap, &n, "{\"v\":%d,\"id\":\"%s\"", CONTRACT_A_VERSION, id->valuestring);
    if (ok && get_count(root, "people_count", &people)) {
        ok = append(out, cap, &n, ",\"people_count\":%u", people);
    }
    if (ok) ok = append(out, cap, &n, ",\"ble_count\":%u,\"sensors\":{", ble);

    /* keys after the sensors, built first so their room is reserved */
    char tail[128];
    int tl = 0;
    append(tail, sizeof(tail), &tl, "}");
    const cJSON *fl = cJSON_GetObjectItemCaseSensitive(root, "floor");
    if (cJSON_IsNumber(fl) && fl->valuedouble == (double)fl->valueint &&
        fl->valueint >= -10 && fl->valueint <= 99) {
        append(tail, sizeof(tail), &tl, ",\"floor\":%d", fl->valueint);
    }
    const cJSON *hz = cJSON_GetObjectItemCaseSensitive(root, "hazard");   /* from the node hazard rules (R18) */
    if (cJSON_IsString(hz) && safe_text(hz->valuestring, REPORT_HAZARD_MAX)) {
        append(tail, sizeof(tail), &tl, ",\"hazard\":\"%s\"", hz->valuestring);
        *alarm = hazard_is_alarm(hz->valuestring);
    }
    const cJSON *rn = cJSON_GetObjectItemCaseSensitive(root, "room_name");
    if (cJSON_IsString(rn) && safe_text(rn->valuestring, REPORT_ROOM_NAME_MAX)) {
        append(tail, sizeof(tail), &tl, ",\"room_name\":\"%s\"", rn->valuestring);
    }
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(root, "online");
    append(tail, sizeof(tail), &tl, ",\"online\":%s}", cJSON_IsFalse(on) ? "false" : "true");
    if (!ok || (size_t)(n + tl) >= cap) { n = 0; goto done; }

    /* sensors stay nested; numbers with a sane key only */
    const cJSON *sensors = cJSON_GetObjectItemCaseSensitive(root, "sensors");
    const cJSON *s;
    bool first = true;
    cJSON_ArrayForEach(s, sensors) {
        if (!cJSON_IsNumber(s) || !s->string || !valid_key(s->string)) continue;
        if (!append(out, cap - tl, &n, "%s\"%s\":%.6g", first ? "" : ",", s->string, s->valuedouble)) {   /* cap - tl keeps the tail room */
            ESP_LOGD(TAG, "%s: sensor %s dropped (size)", id->valuestring, s->string);
            continue;
        }
        first = false;
    }
    memcpy(out + n, tail, tl + 1);
    n += tl;
done:
    cJSON_Delete(root);
    return n;
}

/* ---------- socket, batching, replies ---------- */

static bool socket_open(void)
{
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (s_sock < 0) {
        ESP_LOGW(TAG, "socket() failed: errno %d", errno);
        return false;
    }
    fcntl(s_sock, F_SETFL, fcntl(s_sock, F_GETFL, 0) | O_NONBLOCK);
    ESP_LOGI(TAG, "active -> gateway %s:%d", GW_FALLBACK_IP, GW_UDP_PORT);
    return true;
}

static void teardown(void)
{
    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
        ESP_LOGI(TAG, "stopped (socket closed)");
    }
    s_batch_len = 0;
    s_batch_rooms = 0;
    xQueueReset(s_q);
}

static void flush(void)
{
    if (s_batch_rooms == 0) return;
    s_batch[s_batch_len++] = ']';

    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(GW_UDP_PORT) };
    inet_pton(AF_INET, GW_FALLBACK_IP, &dst.sin_addr);
    int r = sendto(s_sock, s_batch, s_batch_len, 0, (struct sockaddr *)&dst, sizeof(dst));
    if (r < 0) {
        s_send_err++;
        ESP_LOGD(TAG, "sendto failed: errno %d", errno);   /* R6: normal, low severity */
    } else {
        s_dgrams_sent++;
        ESP_LOGI(TAG, "sent %d room(s), %u bytes -> %s:%d", s_batch_rooms,
                 (unsigned)s_batch_len, GW_FALLBACK_IP, GW_UDP_PORT);
        ESP_LOGD(TAG, "%.*s", (int)s_batch_len, s_batch);
    }
    s_batch_len = 0;
    s_batch_rooms = 0;
}

static void add_room(const char *room, int len)
{
    /* separator + room + closing ']' must fit the datagram budget */
    size_t need = (s_batch_rooms ? 1 : 0) + len + 1;
    if (s_batch_rooms && s_batch_len + need > UPLINK_DGRAM_TARGET) flush();
    if (s_batch_rooms == 0) {
        s_batch[0] = '[';
        s_batch_len = 1;
        s_batch_start_ms = now_ms();
    } else {
        s_batch[s_batch_len++] = ',';
    }
    memcpy(s_batch + s_batch_len, room, len);
    s_batch_len += len;
    s_batch_rooms++;
}

static void read_replies(void)
{
    char buf[UPLINK_REPLY_BUF];
    for (;;) {
        int r = recvfrom(s_sock, buf, sizeof(buf) - 1, 0, NULL, NULL);
        if (r <= 0) return;   /* EWOULDBLOCK: nothing pending */
        buf[r] = '\0';
        cJSON *j = cJSON_Parse(buf);
        const cJSON *ok = j ? cJSON_GetObjectItemCaseSensitive(j, "ok") : NULL;
        if (cJSON_IsTrue(ok)) {
            s_replies_ok++;
        } else {
            s_replies_err++;
            ESP_LOGI(TAG, "gateway reply: %s", buf);   /* informational (R11) */
        }
        cJSON_Delete(j);
    }
}

static void log_stats(void)
{
    int64_t now = now_ms();
    if (now - s_last_stats_ms < UPLINK_STATS_LOG_MS) return;
    s_last_stats_ms = now;
    uint32_t replies = s_replies_ok + s_replies_err;
    ESP_LOGI(TAG, "gw %s:%d sent=%lu send_err=%lu replies ok=%lu err=%lu missing=%lu dropped=%lu bad=%lu",
             GW_FALLBACK_IP, GW_UDP_PORT, (unsigned long)s_dgrams_sent, (unsigned long)s_send_err,
             (unsigned long)s_replies_ok, (unsigned long)s_replies_err,
             (unsigned long)(s_dgrams_sent > replies ? s_dgrams_sent - replies : 0),
             (unsigned long)s_dropped, (unsigned long)s_bad_msgs);
}

uint32_t uplink_datagrams_sent(void) { return s_dgrams_sent; }

static void uplink_task(void *arg)
{
    uplink_msg_t m;
    char room[UPLINK_ROOM_MAX_LEN];
    esp_task_wdt_add(NULL);   /* a hung uplink resets the chip (task watchdog) */
    for (;;) {
        esp_task_wdt_reset();   /* every pass is <= UPLINK_RETRY_MS */
        if (!s_active) {
            teardown();
            vTaskDelay(pdMS_TO_TICKS(UPLINK_POLL_MS));
            continue;
        }
        if (s_sock < 0 && !socket_open()) {
            vTaskDelay(pdMS_TO_TICKS(UPLINK_RETRY_MS));
            continue;
        }

        TickType_t wait = pdMS_TO_TICKS(UPLINK_POLL_MS);
        if (s_batch_rooms) {
            int64_t left = s_batch_start_ms + UPLINK_BATCH_MS - now_ms();
            if (left < UPLINK_POLL_MS) wait = left > 0 ? pdMS_TO_TICKS(left) : 0;
        }
        if (xQueueReceive(s_q, &m, wait) == pdTRUE) {
            bool alarm;
            int len = normalize_room(m.data, m.len, room, sizeof(room), &alarm);
            if (len > 0) {
                add_room(room, len);
                /* R24: an alarm leaves now; the rest of the batch goes with it */
                if (alarm && HAZARD_URGENT_ENABLED) flush();
            } else {
                s_bad_msgs++;
                ESP_LOGD(TAG, "unusable node report: %.*s", m.len, m.data);
            }
        }
        if (s_batch_rooms && now_ms() - s_batch_start_ms >= UPLINK_BATCH_MS) flush();
        read_replies();
        log_stats();
    }
}

esp_err_t uplink_init(void)
{
    s_q = xQueueCreate(UPLINK_QUEUE_LEN, sizeof(uplink_msg_t));
    if (!s_q) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(uplink_task, "uplink", UPLINK_TASK_STACK, NULL, UPLINK_TASK_PRIO, NULL, CORE_NET) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void uplink_set_active(bool active)
{
    if (active != s_active) ESP_LOGI(TAG, "set active=%d", active);
    s_active = active;
}

esp_err_t uplink_submit(const uint8_t *data, size_t len)
{
    if (!s_active || !s_q) return ESP_ERR_INVALID_STATE;
    if (len == 0 || len > CONTRACT_A_MAX_LEN) {
        s_bad_msgs++;
        return ESP_ERR_INVALID_SIZE;
    }
    uplink_msg_t m = { .len = (uint16_t)len };
    memcpy(m.data, data, len);
    m.data[len] = '\0';
    if (xQueueSend(s_q, &m, 0) != pdTRUE) {
        /* latest data wins: drop the OLDEST waiting report, keep the new one */
        uplink_msg_t old;
        xQueueReceive(s_q, &old, 0);
        s_dropped++;
        ESP_LOGD(TAG, "queue full, oldest report dropped");
        if (xQueueSend(s_q, &m, 0) != pdTRUE) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
