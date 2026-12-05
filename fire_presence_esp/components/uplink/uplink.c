#include "uplink.h"
#include "config.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <fcntl.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "gateway_discovery.h"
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
static uint32_t s_replies_ok, s_replies_err, s_missing, s_no_gw;
static uint32_t s_consecutive_missing;
static bool     s_awaiting_reply, s_last_reply_ok;
static int64_t  s_reply_deadline_ms;
static char     s_gw_ip[GW_IP_STR_LEN];
static gw_ip_source_t s_gw_src;

static const char *gw_src_name(gw_ip_source_t s)
{
    switch (s) {
    case GW_SRC_BEACON:    return "beacon";
    case GW_SRC_FALLBACK:  return "fallback";
    case GW_SRC_RESOLVING: return "resolving";
    default:               return "none";
    }
}
static int64_t  s_last_stats_ms;

static const char *const s_reserved[] = {
    "room_id", "id", "room_name", "name", "people_count", "people",
    "hazard", "online", "rooms", "ble_devices", "vision_entries", "vision_exits",
};

/* contract A "vision" -> true + values only if all three are valid integers */
static bool parse_vision(const cJSON *root, unsigned long *in, unsigned long *out, unsigned long *occ)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "vision");
    const cJSON *e = cJSON_GetObjectItemCaseSensitive(v, "entries");
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(v, "exits");
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(v, "occupancy");
    if (!cJSON_IsNumber(e) || !cJSON_IsNumber(x) || !cJSON_IsNumber(o) ||
        e->valuedouble < 0 || x->valuedouble < 0 || o->valuedouble < 0) {
        return false;
    }
    *in = (unsigned long)e->valuedouble;
    *out = (unsigned long)x->valuedouble;
    *occ = (unsigned long)o->valuedouble;
    return true;
}

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---------- contract A -> contract B mapping ---------- */

static bool valid_key(const char *k)
{
    size_t n = strlen(k);
    if (n == 0 || n > UPLINK_MAX_KEY_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if (!(isalnum((unsigned char)k[i]) || k[i] == '_')) return false;
    }
    for (size_t i = 0; i < sizeof(s_reserved) / sizeof(s_reserved[0]); i++) {
        if (strcmp(k, s_reserved[i]) == 0) return false;
    }
    return true;
}

/* "node-XXXXXX" -> room_id; false if not that exact shape */
static bool parse_node_id(const char *id, uint32_t *room_id)
{
    size_t plen = strlen(NODE_ID_PREFIX);
    if (strncmp(id, NODE_ID_PREFIX, plen) != 0 || strlen(id) != plen + 6) return false;
    for (size_t i = plen; i < plen + 6; i++) {
        if (!isxdigit((unsigned char)id[i])) return false;
    }
    *room_id = (uint32_t)strtoul(id + plen, NULL, 16);
    return true;
}

/* Returns bytes written into out, or 0 if the message is unusable. */
static int map_to_room(const char *json, size_t len, char *out, size_t cap)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return 0;

    int n = 0;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    const cJSON *bc = cJSON_GetObjectItemCaseSensitive(root, "ble_count");
    uint32_t room_id;
    if (!cJSON_IsString(id) || !parse_node_id(id->valuestring, &room_id) ||
        !cJSON_IsNumber(bc) || bc->valuedouble < 0) {
        goto done;
    }
    unsigned long ble = (unsigned long)bc->valuedouble, v_in, v_out, v_occ;
    bool vision = parse_vision(root, &v_in, &v_out, &v_occ);

    n = snprintf(out, cap, "{\"room_id\":%lu,\"room_name\":\"%s\",\"online\":true,\"ble_devices\":%lu",
                 (unsigned long)room_id, id->valuestring, ble);
    if (n < 0 || (size_t)n >= cap) { n = 0; goto done; }

    /* people_count per PEOPLE_COUNT_SOURCE; omitted (not faked) if unknown */
    bool have_people = true;
    unsigned long people = ble;
#if PEOPLE_COUNT_SOURCE == PEOPLE_COUNT_SOURCE_AUTO
    if (vision) people = v_occ;
#elif PEOPLE_COUNT_SOURCE == PEOPLE_COUNT_SOURCE_VISION
    have_people = vision;
    people = v_occ;
#endif
    int w = 0;
    if (have_people) w = snprintf(out + n, cap - n, ",\"people_count\":%lu", people);
    if (w >= 0 && (size_t)(n + w) < cap) n += w;
    if (vision) {
        w = snprintf(out + n, cap - n, ",\"vision_entries\":%lu,\"vision_exits\":%lu", v_in, v_out);
        if (w >= 0 && (size_t)(n + w) < cap) n += w;
    }

    /* flatten sensors generically; hazard is never sent from here */
    const cJSON *sensors = cJSON_GetObjectItemCaseSensitive(root, "sensors");
    const cJSON *s;
    cJSON_ArrayForEach(s, sensors) {
        if (!cJSON_IsNumber(s) || !s->string || !valid_key(s->string)) continue;
        int w = snprintf(out + n, cap - n, ",\"%s\":%.6g", s->string, s->valuedouble);
        if (w < 0 || (size_t)(n + w) >= cap - 1) {   /* keep room for '}' */
            ESP_LOGD(TAG, "room %lu: sensor %s dropped (size)", (unsigned long)room_id, s->string);
            out[n] = '\0';
            continue;
        }
        n += w;
    }
    out[n++] = '}';
    out[n] = '\0';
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
    ESP_LOGI(TAG, "active (gateway resolved per datagram via discovery, port %d)", GW_UDP_PORT);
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
    s_awaiting_reply = false;
    s_consecutive_missing = 0;
    xQueueReset(s_q);
}

static void flush(void)
{
    if (s_batch_rooms == 0) return;
    s_batch[s_batch_len++] = ']';

    gw_ip_source_t src;
    char ip[GW_IP_STR_LEN];
    if (gateway_discovery_get_ip(ip, &src) != ESP_OK) {
        s_no_gw++;   /* first seconds after boot: no beacon yet, fallback not due */
        ESP_LOGD(TAG, "no gateway IP yet, %d room(s) dropped", s_batch_rooms);
        s_batch_len = 0;
        s_batch_rooms = 0;
        return;
    }
    if (strcmp(ip, s_gw_ip) != 0 || src != s_gw_src) {
        ESP_LOGI(TAG, "gateway now %s:%d (%s)", ip, GW_UDP_PORT, gw_src_name(src));
        strlcpy(s_gw_ip, ip, sizeof(s_gw_ip));
        s_gw_src = src;
    }
    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(GW_UDP_PORT) };
    inet_pton(AF_INET, ip, &dst.sin_addr);
    int r = sendto(s_sock, s_batch, s_batch_len, 0, (struct sockaddr *)&dst, sizeof(dst));
    if (r < 0) {
        s_send_err++;
        ESP_LOGD(TAG, "sendto failed: errno %d", errno);   /* R6: normal, low severity */
    } else {
        s_dgrams_sent++;
        if (!s_awaiting_reply) {   /* one outstanding reply check at a time */
            s_awaiting_reply = true;
            s_reply_deadline_ms = now_ms() + GW_REPLY_TIMEOUT_MS;
        }
        ESP_LOGI(TAG, "sent %d room(s), %u bytes -> %s:%d", s_batch_rooms,
                 (unsigned)s_batch_len, ip, GW_UDP_PORT);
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
        s_awaiting_reply = false;
        s_consecutive_missing = 0;
        s_last_reply_ok = cJSON_IsTrue(ok);
        if (s_last_reply_ok) {
            s_replies_ok++;
        } else {
            s_replies_err++;
            ESP_LOGI(TAG, "gateway reply: %s", buf);   /* informational (R11) */
        }
        cJSON_Delete(j);
    }
}

/* R9/R11: replies are never waited for; a missing one is only counted */
static void check_reply_timeout(void)
{
    if (!s_awaiting_reply || now_ms() < s_reply_deadline_ms) return;
    s_awaiting_reply = false;
    s_missing++;
    if (++s_consecutive_missing >= GW_MISSING_REPLIES_RERESOLVE) {
        s_consecutive_missing = 0;
        gateway_discovery_notify_failure();
    }
}

static void log_stats(void)
{
    int64_t now = now_ms();
    if (now - s_last_stats_ms < UPLINK_STATS_LOG_MS) return;
    s_last_stats_ms = now;
    ESP_LOGI(TAG, "gw %s:%d (%s) sent=%lu send_err=%lu replies ok=%lu err=%lu last_ok=%d "
                  "missing=%lu (in a row %lu) no_gw=%lu dropped=%lu bad=%lu",
             s_gw_ip[0] ? s_gw_ip : "-", GW_UDP_PORT, gw_src_name(s_gw_src),
             (unsigned long)s_dgrams_sent, (unsigned long)s_send_err,
             (unsigned long)s_replies_ok, (unsigned long)s_replies_err, s_last_reply_ok,
             (unsigned long)s_missing, (unsigned long)s_consecutive_missing,
             (unsigned long)s_no_gw, (unsigned long)s_dropped, (unsigned long)s_bad_msgs);
}

static void uplink_task(void *arg)
{
    uplink_msg_t m;
    char room[UPLINK_ROOM_MAX_LEN];
    for (;;) {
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
            int len = map_to_room(m.data, m.len, room, sizeof(room));
            if (len > 0) {
                add_room(room, len);
            } else {
                s_bad_msgs++;
                ESP_LOGD(TAG, "unusable contract A message: %.*s", m.len, m.data);
            }
        }
        if (s_batch_rooms && now_ms() - s_batch_start_ms >= UPLINK_BATCH_MS) flush();
        read_replies();
        check_reply_timeout();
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
        s_dropped++;
        ESP_LOGD(TAG, "queue full, report dropped");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
