#include "capture_relay.h"
#include "config.h"
#include "mesh_net.h"
#include "camera_vision.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "capture_relay";

enum { MSG_REQ = 1, MSG_DATA = 2, MSG_ERR = 3 };

typedef struct __attribute__((packed)) {
    uint8_t  magic;     /* CAPTURE_RELAY_MAGIC */
    uint8_t  type;      /* MSG_* */
    uint16_t req_id;    /* echoed by the node */
    uint32_t total;     /* DATA: JPEG size; ERR: esp_err_t */
    uint32_t offset;    /* DATA: position of this chunk */
} relay_hdr_t;

_Static_assert(sizeof(relay_hdr_t) == 12, "relay header layout");
_Static_assert(sizeof(relay_hdr_t) + CAPTURE_RELAY_CHUNK <= MESH_RX_BUF_SIZE,
               "a picture chunk must fit the mesh receive buffer");
_Static_assert(MESH_RX_BUF_SIZE <= 1472, "MESH_MPS");

bool capture_relay_is_msg(const uint8_t *data, size_t len)
{
    return len >= sizeof(relay_hdr_t) && data[0] == CAPTURE_RELAY_MAGIC;
}

/* ================= node side ================= */

static volatile bool s_node_busy;
static uint16_t      s_node_req;

static void send_retry(const uint8_t *msg, size_t len, bool *ok)
{
    /* pace: send the next piece only when the previous ones have left, so a
     * picture never fills the mesh queue (which only keeps the latest data) */
    for (int w = 0; *ok && mesh_net_upstream_pending() >= CAPTURE_RELAY_MAX_PENDING; w++) {
        if (w >= CAPTURE_RELAY_PACE_WAITS) { *ok = false; return; }   /* link stalled */
        vTaskDelay(pdMS_TO_TICKS(CAPTURE_RELAY_RETRY_MS));
    }
    for (int i = 0; *ok && i <= CAPTURE_RELAY_SEND_RETRIES; i++) {
        if (mesh_net_send_to_root(msg, len) == ESP_OK) return;
        vTaskDelay(pdMS_TO_TICKS(CAPTURE_RELAY_RETRY_MS));   /* queue full or no route yet */
    }
    *ok = false;
}

static void node_task(void *arg)
{
    uint16_t req = s_node_req;
    uint8_t *jpg = NULL;
    size_t len = 0;
    esp_err_t err = camera_vision_capture_jpeg(CAPTURE_TIMEOUT_MS, &jpg, &len);
    if (err == ESP_OK && len > CAPTURE_RELAY_MAX_BYTES) err = ESP_ERR_INVALID_SIZE;

    bool ok = true;
    if (err != ESP_OK) {
        relay_hdr_t h = { CAPTURE_RELAY_MAGIC, MSG_ERR, req, (uint32_t)err, 0 };
        send_retry((const uint8_t *)&h, sizeof(h), &ok);
        ESP_LOGW(TAG, "picture request %u: %s", req, esp_err_to_name(err));
    } else {
        uint8_t msg[sizeof(relay_hdr_t) + CAPTURE_RELAY_CHUNK];   /* on the short-lived stack */
        for (size_t off = 0; ok && off < len; off += CAPTURE_RELAY_CHUNK) {
            size_t n = len - off < CAPTURE_RELAY_CHUNK ? len - off : CAPTURE_RELAY_CHUNK;
            relay_hdr_t h = { CAPTURE_RELAY_MAGIC, MSG_DATA, req, (uint32_t)len, (uint32_t)off };
            memcpy(msg, &h, sizeof(h));
            memcpy(msg + sizeof(h), jpg + off, n);
            send_retry(msg, sizeof(h) + n, &ok);
        }
        ESP_LOGI(TAG, "picture request %u: %u bytes sent to root: %s", req, (unsigned)len,
                 ok ? "ok" : "mesh send failed");
    }
    free(jpg);          /* the picture exists only for this one transfer */
    s_node_busy = false;
    vTaskDelete(NULL);
}

void capture_relay_on_node_rx(const uint8_t from[6], const uint8_t *data, size_t len)
{
    if (!CAPTURE_HTTP_ENABLED || !capture_relay_is_msg(data, len)) return;
    relay_hdr_t h;
    memcpy(&h, data, sizeof(h));
    if (h.type != MSG_REQ) return;
    if (s_node_busy) {   /* one at a time; the root will time out on the extra one */
        ESP_LOGW(TAG, "picture request %u ignored: busy", h.req_id);
        return;
    }
    s_node_busy = true;
    s_node_req = h.req_id;
    /* own short-lived task: the picture can wait for an inference (seconds),
     * which must not hold up mesh_rx, and its stack is freed afterwards */
    if (xTaskCreatePinnedToCore(node_task, "cap_relay", CAPTURE_RELAY_TASK_STACK, NULL,
                                CAPTURE_RELAY_TASK_PRIO, NULL, CORE_NET) != pdPASS) {
        s_node_busy = false;
        ESP_LOGW(TAG, "picture request %u: no memory for the relay task", h.req_id);
    }
}

/* ================= root side ================= */

static SemaphoreHandle_t s_lock;        /* guards the fields below (mesh_rx vs requester) */
static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_done;        /* mesh_rx -> requester */
static StaticSemaphore_t s_done_buf;
static SemaphoreHandle_t s_one;         /* one fetch at a time */
static StaticSemaphore_t s_one_buf;
static portMUX_TYPE      s_init_mux = portMUX_INITIALIZER_UNLOCKED;

static bool      s_active;
static uint16_t  s_req_id;
static uint8_t   s_from[6];
static uint8_t  *s_buf;
static size_t    s_total, s_next;
static esp_err_t s_err;
static bool      s_finished;

static void root_init_once(void)
{
    portENTER_CRITICAL(&s_init_mux);
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
        s_done = xSemaphoreCreateBinaryStatic(&s_done_buf);
        s_one  = xSemaphoreCreateMutexStatic(&s_one_buf);
    }
    portEXIT_CRITICAL(&s_init_mux);
}

static void finish(esp_err_t err)   /* s_lock held */
{
    if (s_finished) return;
    s_err = err;
    s_finished = true;
    xSemaphoreGive(s_done);
}

void capture_relay_on_root_rx(const uint8_t from[6], const uint8_t *data, size_t len)
{
    if (!s_lock || !capture_relay_is_msg(data, len)) return;
    relay_hdr_t h;
    memcpy(&h, data, sizeof(h));
    const uint8_t *payload = data + sizeof(h);
    size_t n = len - sizeof(h);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_active && !s_finished && h.req_id == s_req_id && memcmp(from, s_from, 6) == 0) {
        if (h.type == MSG_ERR) {
            finish((esp_err_t)h.total);
        } else if (h.type == MSG_DATA) {
            if (s_next == 0 && h.offset == 0) s_total = h.total;
            if (h.total != s_total || h.total > CAPTURE_RELAY_MAX_BYTES ||
                h.offset != s_next || n > s_total - s_next) {
                finish(ESP_ERR_INVALID_RESPONSE);   /* lost or out-of-order chunk */
            } else {
                memcpy(s_buf + s_next, payload, n);
                s_next += n;
                if (s_next == s_total) finish(ESP_OK);
            }
        }
    }
    xSemaphoreGive(s_lock);
}

esp_err_t capture_relay_fetch(const uint8_t mac[6], uint32_t timeout_ms, uint8_t **jpg, size_t *len)
{
    *jpg = NULL;
    *len = 0;
    if (!CAPTURE_HTTP_ENABLED || !mesh_net_is_root()) return ESP_ERR_INVALID_STATE;
    root_init_once();
    if (xSemaphoreTake(s_one, 0) != pdTRUE) return ESP_ERR_INVALID_STATE;   /* busy */

    uint8_t *buf = heap_caps_malloc(CAPTURE_RELAY_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { xSemaphoreGive(s_one); return ESP_ERR_NO_MEM; }

    static uint16_t next_id;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_req_id = ++next_id;
    memcpy(s_from, mac, 6);
    s_buf = buf;
    s_total = s_next = 0;
    s_finished = false;
    s_err = ESP_ERR_TIMEOUT;
    s_active = true;
    xSemaphoreTake(s_done, 0);          /* drop a stale signal */
    relay_hdr_t h = { CAPTURE_RELAY_MAGIC, MSG_REQ, s_req_id, 0, 0 };
    xSemaphoreGive(s_lock);

    esp_err_t err = mesh_net_send_to_node(mac, (const uint8_t *)&h, sizeof(h));
    if (err == ESP_OK) xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms));

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_active = false;                   /* late chunks are ignored from here on */
    if (err == ESP_OK) err = s_err;
    size_t got = s_total;
    s_buf = NULL;
    xSemaphoreGive(s_lock);

    if (err == ESP_OK) {
        *jpg = buf;
        *len = got;
    } else {
        free(buf);
    }
    xSemaphoreGive(s_one);
    return err;
}
