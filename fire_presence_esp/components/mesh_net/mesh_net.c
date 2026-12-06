#include "mesh_net.h"
#include "config.h"

#include <string.h>
#include <strings.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_mesh.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mesh_net";
static const uint8_t s_mesh_id[6] = MESH_ID_BYTES;

static mesh_net_callbacks_t s_cb;
static esp_netif_t *s_netif_sta;
static char s_node_id[NODE_ID_LEN];
static uint8_t s_self_mac[6];
static uint8_t s_rx_buf[MESH_RX_BUF_SIZE];

static volatile bool s_started, s_connected, s_is_root, s_has_ip;
static volatile int s_layer = -1;
static volatile uint32_t s_send_ok, s_send_fail, s_flushed;
/* recovery ladder (R22): time sends started failing (0 = working), stage reached */
static volatile uint32_t s_fail_since_ms;   /* 32-bit: written by several tasks; 0 = working */
static volatile esp_err_t s_last_err;
static int      s_stage;
static uint32_t now_ms32(void)   /* never 0, so 0 can mean "not failing" */
{
    uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
    return t ? t : 1;
}
static bool     s_heap_low;
static volatile bool s_restarting;     /* R22 mesh restart running or not yet succeeded */
static uint32_t s_restart_try_ms;
static uint32_t s_reconnects, s_restarts;

static void update_root_state(void)
{
    bool now = s_started && esp_mesh_is_root();
    if (now == s_is_root) {
        return;
    }
    s_is_root = now;
    ESP_LOGI(TAG, "%s", now ? "became ROOT" : "no longer root");
    if (!now && s_has_ip) {
        s_has_ip = false;
        if (s_cb.on_root_ip) s_cb.on_root_ip(false);
    }
    if (s_cb.on_root_changed) s_cb.on_root_changed(now);
}

static void mesh_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case MESH_EVENT_STARTED:
        s_started = true;
        s_restarting = false;
        ESP_LOGI(TAG, "mesh started, id " MACSTR, MAC2STR(s_mesh_id));
        break;
    case MESH_EVENT_STOPPED:
        s_started = false;
        s_connected = false;
        update_root_state();
        break;
    case MESH_EVENT_PARENT_CONNECTED: {
        s_connected = true;
        s_layer = esp_mesh_get_layer();
        mesh_addr_t parent;
        esp_mesh_get_parent_bssid(&parent);
        ESP_LOGI(TAG, "parent connected " MACSTR ", layer %d%s",
                 MAC2STR(parent.addr), s_layer, esp_mesh_is_root() ? " (root)" : "");
        if (esp_mesh_is_root()) {
            /* root needs DHCP on the router link */
            esp_netif_dhcpc_stop(s_netif_sta);
            esp_netif_dhcpc_start(s_netif_sta);
        }
        update_root_state();
        break;
    }
    case MESH_EVENT_PARENT_DISCONNECTED:
        s_connected = false;
        ESP_LOGW(TAG, "parent disconnected");
        if (s_is_root) {
            esp_mesh_post_toDS_state(false);
        }
        update_root_state();
        break;
    case MESH_EVENT_LAYER_CHANGE:
        s_layer = ((mesh_event_layer_change_t *)data)->new_layer;
        ESP_LOGI(TAG, "layer -> %d", s_layer);
        update_root_state();
        break;
    case MESH_EVENT_ROOT_ADDRESS:
        ESP_LOGI(TAG, "root address " MACSTR, MAC2STR(((mesh_event_root_address_t *)data)->addr));
        break;
    case MESH_EVENT_CHILD_CONNECTED:
        ESP_LOGI(TAG, "child connected " MACSTR, MAC2STR(((mesh_event_child_connected_t *)data)->mac));
        break;
    case MESH_EVENT_CHILD_DISCONNECTED:
        ESP_LOGI(TAG, "child disconnected " MACSTR, MAC2STR(((mesh_event_child_disconnected_t *)data)->mac));
        break;
    case MESH_EVENT_TODS_STATE:
        ESP_LOGI(TAG, "toDS state %d", *(mesh_event_toDS_state_t *)data);
        break;
    case MESH_EVENT_NO_PARENT_FOUND:
        ESP_LOGW(TAG, "no parent found (check router SSID/password/channel)");
        break;
    default:
        ESP_LOGD(TAG, "mesh event %ld", (long)id);
        break;
    }
}

static void ip_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = data;
        ESP_LOGI(TAG, "root got IP " IPSTR, IP2STR(&ev->ip_info.ip));
        s_has_ip = true;
        esp_mesh_post_toDS_state(true);
        if (s_cb.on_root_ip) s_cb.on_root_ip(true);
    } else if (id == IP_EVENT_STA_LOST_IP) {
        ESP_LOGW(TAG, "root lost IP");
        s_has_ip = false;
        esp_mesh_post_toDS_state(false);
        if (s_cb.on_root_ip) s_cb.on_root_ip(false);
    }
}

static void mesh_rx_task(void *arg)
{
    mesh_addr_t from;
    mesh_data_t data;
    int flag;
    for (;;) {
        data.data = s_rx_buf;
        data.size = sizeof(s_rx_buf);
        flag = 0;
        esp_err_t err = esp_mesh_recv(&from, &data, portMAX_DELAY, &flag, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGD(TAG, "recv: %s", esp_err_to_name(err));
            /* mesh stopped (R22 restart): every call makes the library print
             * "mesh is not inited", so poll slowly until it is back */
            vTaskDelay(pdMS_TO_TICKS(s_started ? 100 : MESH_RX_IDLE_POLL_MS));
            continue;
        }
        if (s_is_root) {
            if (s_cb.on_root_rx) s_cb.on_root_rx(from.addr, data.data, data.size);
        } else if (s_cb.on_node_rx) {
            s_cb.on_node_rx(from.addr, data.data, data.size);
        }
    }
}

/* All settings that must be made while the mesh is stopped: at init, and
 * again before a mesh restart (R22), because esp_mesh_stop resets them. */
static esp_err_t mesh_configure(void)
{
    esp_err_t e = ESP_OK, r;
#define TRY(x) do { r = (x); if (r != ESP_OK && e == ESP_OK) e = r; } while (0)
    TRY(esp_mesh_set_topology(MESH_TOPO_TREE));
    TRY(esp_mesh_set_max_layer(MESH_MAX_LAYER));
    TRY(esp_mesh_set_vote_percentage(MESH_VOTE_PERCENTAGE));
    TRY(esp_mesh_set_xon_qsize(MESH_XON_QSIZE));
    TRY(esp_mesh_set_ap_assoc_expire(MESH_AP_ASSOC_EXPIRE_S));
    TRY(esp_mesh_send_block_time(MESH_SEND_BLOCK_MS));
    TRY(esp_mesh_disable_ps());

    mesh_cfg_t cfg = MESH_INIT_CONFIG_DEFAULT();
    memcpy(cfg.mesh_id.addr, s_mesh_id, sizeof(s_mesh_id));
    cfg.channel = MESH_CHANNEL;
    cfg.router.ssid_len = strlen(MESH_ROUTER_SSID);
    memcpy(cfg.router.ssid, MESH_ROUTER_SSID, cfg.router.ssid_len);
    memcpy(cfg.router.password, MESH_ROUTER_PASSWORD, strlen(MESH_ROUTER_PASSWORD));
    TRY(esp_mesh_set_ap_authmode(MESH_AP_AUTHMODE));
    cfg.mesh_ap.max_connection = MESH_AP_MAX_CONNECTIONS;
    cfg.mesh_ap.nonmesh_max_connection = MESH_NONMESH_MAX_CONN;
    memcpy(cfg.mesh_ap.password, MESH_AP_PASSWORD, strlen(MESH_AP_PASSWORD));
    TRY(esp_mesh_set_config(&cfg));
#undef TRY
    return e;
}

esp_err_t mesh_net_init(const mesh_net_callbacks_t *cb)
{
    if (cb) s_cb = *cb;

    ESP_ERROR_CHECK(esp_efuse_mac_get_default(s_self_mac));
    snprintf(s_node_id, sizeof(s_node_id), NODE_ID_PREFIX "%02X%02X%02X",
             s_self_mac[3], s_self_mac[4], s_self_mac[5]);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_mesh_netifs(&s_netif_sta, NULL));

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(esp_mesh_init());
    ESP_ERROR_CHECK(esp_event_handler_register(MESH_EVENT, ESP_EVENT_ANY_ID, mesh_event_handler, NULL));
    ESP_ERROR_CHECK(mesh_configure());

    BaseType_t ok = xTaskCreatePinnedToCore(mesh_rx_task, "mesh_rx", MESH_RX_TASK_STACK, NULL,
                                            MESH_RX_TASK_PRIO, NULL, CORE_NET);
    ESP_ERROR_CHECK(ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_LOGI(TAG, "init done, %s, router \"%s\" ch %d", s_node_id, MESH_ROUTER_SSID, MESH_CHANNEL);
    return ESP_OK;
}

esp_err_t mesh_net_start(void)
{
    ESP_ERROR_CHECK(esp_mesh_start());
    return ESP_OK;
}

int mesh_net_upstream_pending(void)
{
    mesh_tx_pending_t p;
    if (s_is_root || esp_mesh_get_tx_pending(&p) != ESP_OK) return 0;
    return p.to_parent + p.to_parent_p2p;
}

/* Latest data wins: packets still waiting for the parent are older than
 * the one being sent. Drop them instead of letting them pile up in the
 * internal heap (ESP_ERR_MESH_NO_MEMORY). */
static void flush_upstream(const char *why, int pending)
{
    esp_mesh_flush_upstream_packets();
    uint32_t n = ++s_flushed;
    if (n == 1 || n % 20 == 0) {   /* rate-limited */
        ESP_LOGW(TAG, "dropped %d stale upstream packet(s): %s (total flushes %lu)",
                 pending, why, (unsigned long)n);
    }
}

esp_err_t mesh_net_send_to_root(const uint8_t *data, size_t len)
{
    if (s_is_root) {
        /* the root's own message takes the same path as forwarded ones */
        if (s_cb.on_root_rx) s_cb.on_root_rx(s_self_mac, data, len);
        s_send_ok++;
        return ESP_OK;
    }
    if (!s_connected) {
        s_send_fail++;
        s_last_err = ESP_ERR_INVALID_STATE;
        if (!s_fail_since_ms) s_fail_since_ms = now_ms32();
        ESP_LOGD(TAG, "send skipped: no parent");
        return ESP_ERR_INVALID_STATE;
    }
    int pending = mesh_net_upstream_pending();
    if (pending > MESH_UPSTREAM_STALE_MAX) flush_upstream("link stalled", pending);

    mesh_data_t md = {
        .data  = (uint8_t *)data,
        .size  = len,
        .proto = MESH_PROTO_BIN,
        .tos   = MESH_TOS_P2P,   /* required toward root; blocks <= MESH_SEND_BLOCK_MS */
    };
    esp_err_t err = esp_mesh_send(NULL, &md, MESH_DATA_P2P, NULL, 0);
    if (err == ESP_ERR_MESH_NO_MEMORY || err == ESP_ERR_MESH_QUEUE_FULL) {
        /* the old packets are what fills memory: drop them, send the new one */
        flush_upstream(esp_err_to_name(err), pending);
        err = esp_mesh_send(NULL, &md, MESH_DATA_P2P, NULL, 0);
    }
    if (err != ESP_OK) {
        s_send_fail++;
        s_last_err = err;
        if (!s_fail_since_ms) s_fail_since_ms = now_ms32();
        ESP_LOGD(TAG, "send failed: %s", esp_err_to_name(err));
        return err;
    }
    s_send_ok++;
    s_fail_since_ms = 0;
    return ESP_OK;
}

/* ---- recovery ladder (R22) ---- */

static void log_memory(const char *why)
{
    mesh_tx_pending_t p = {0};
    esp_mesh_get_tx_pending(&p);
    wifi_ap_record_t ap = {0};
    esp_wifi_sta_get_ap_info(&ap);
    ESP_LOGW(TAG, "%s | last error %s | internal RAM free %u, largest block %u, min %u | "
             "pending to parent %d+%d, to children %d+%d, mgmt %d | parent rssi %d layer %d",
             why, esp_err_to_name(s_last_err),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             p.to_parent, p.to_parent_p2p, p.to_child, p.to_child_p2p, p.mgmt,
             ap.rssi, s_layer);
}

/* Stop and start the mesh stack. esp_mesh_stop() also un-initialises the
 * mesh on this ESP-IDF version, so init (and the settings) are redone. */
static void mesh_restart(void)
{
    s_restarting = true;
    s_restart_try_ms = now_ms32();
    esp_err_t e = ESP_OK;
    if (s_started) {
        e = esp_mesh_stop();
        vTaskDelay(pdMS_TO_TICKS(MESH_RECOVER_GAP_MS));
    }
    const char *step = "stop";
    if (e == ESP_OK) {
        step = "configure";
        e = mesh_configure();
        if (e != ESP_OK) {   /* typically ESP_ERR_MESH_NOT_INIT after stop */
            step = "init";
            e = esp_mesh_init();
            if (e == ESP_OK) { step = "configure"; e = mesh_configure(); }
        }
    }
    if (e == ESP_OK) { step = "start"; e = esp_mesh_start(); }
    if (e == ESP_OK) {
        ESP_LOGW(TAG, "mesh restarted (internal RAM free now %u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    } else {
        ESP_LOGE(TAG, "mesh restart failed at %s: %s; retrying in %d s", step,
                 esp_err_to_name(e), MESH_RECOVER_RETRY_S);
    }
}

void mesh_net_check_health(void)
{
    if (s_restarting) {
        /* the mesh is down after our own restart: keep trying, never stay down */
        if (!s_started && now_ms32() - s_restart_try_ms >= MESH_RECOVER_RETRY_S * 1000) {
            mesh_restart();
        }
        return;
    }
    if (!s_started || s_is_root) {   /* root problems are the uplink's (watchdog) */
        s_stage = 0;
        return;
    }

    /* early: memory for the next packet is getting tight -> drop queued ones */
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (largest < MESH_HEAP_LOW_BYTES) {
        if (!s_heap_low) log_memory("internal RAM low: dropping queued mesh packets");
        s_heap_low = true;
        esp_mesh_flush_upstream_packets();
        s_flushed++;
    } else if (largest > 2 * MESH_HEAP_LOW_BYTES) {
        s_heap_low = false;
    }

    uint32_t since = s_fail_since_ms;
    if (!since) {
        if (s_stage) ESP_LOGI(TAG, "sending works again (recovered at stage %d)", s_stage);
        s_stage = 0;
        return;
    }
    uint32_t failing_ms = now_ms32() - since;   /* wrap-safe */
    if (s_stage == 0) {
        log_memory("sends to the root failing");
        s_stage = 1;
    }
    if (s_stage == 1 && failing_ms >= MESH_RECOVER_RECONNECT_S * 1000) {
        log_memory("still failing: dropping queued packets and the parent link, rejoining");
        s_reconnects++;
        esp_mesh_flush_upstream_packets();
        esp_mesh_disconnect();
        vTaskDelay(pdMS_TO_TICKS(MESH_RECOVER_GAP_MS));
        esp_mesh_connect();
        s_stage = 2;
    } else if (s_stage == 2 && failing_ms >= MESH_RECOVER_RESTART_S * 1000) {
        log_memory("still failing: restarting the mesh stack (frees all its queues, no reboot)");
        s_restarts++;
        s_stage = 3;
        mesh_restart();   /* next and last step: the no-data watchdog reboot */
    }
}

esp_err_t mesh_net_send_to_node(const uint8_t mac[6], const uint8_t *data, size_t len)
{
    if (!s_is_root) return ESP_ERR_INVALID_STATE;
    if (len > MESH_RX_BUF_SIZE) return ESP_ERR_INVALID_SIZE;
    mesh_addr_t to;
    memcpy(to.addr, mac, 6);
    mesh_data_t md = {
        .data  = (uint8_t *)data,
        .size  = len,
        .proto = MESH_PROTO_BIN,
        .tos   = MESH_TOS_P2P,
    };
    esp_err_t err = esp_mesh_send(&to, &md, MESH_DATA_P2P, NULL, 0);
    if (err != ESP_OK) {
        s_send_fail++;
        ESP_LOGD(TAG, "send to " MACSTR " failed: %s", MAC2STR(mac), esp_err_to_name(err));
        return err;
    }
    s_send_ok++;
    return ESP_OK;
}

bool mesh_net_find_node(const char *node_id, uint8_t mac[6])
{
    if (!s_is_root || !node_id) return false;
    mesh_addr_t table[MESH_FIND_MAX_NODES];
    int n = 0;
    if (esp_mesh_get_routing_table(table, sizeof(table), &n) != ESP_OK) return false;
    char id[NODE_ID_LEN];
    for (int i = 0; i < n; i++) {
        snprintf(id, sizeof(id), NODE_ID_PREFIX "%02X%02X%02X",
                 table[i].addr[3], table[i].addr[4], table[i].addr[5]);
        if (strcasecmp(id, node_id) == 0) {
            memcpy(mac, table[i].addr, 6);
            return true;
        }
    }
    return false;
}

bool mesh_net_is_root(void) { return s_is_root; }

const char *mesh_net_node_id(void) { return s_node_id; }

void mesh_net_get_status(mesh_net_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->started   = s_started;
    out->connected = s_connected;
    out->is_root   = s_is_root;
    out->has_ip    = s_has_ip;
    out->layer     = s_layer;
    out->send_ok   = s_send_ok;
    out->send_fail = s_send_fail;
    out->flushed   = s_flushed;
    out->reconnects = s_reconnects;
    out->restarts  = s_restarts;
    out->upstream_pending = mesh_net_upstream_pending();
    if (s_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) out->parent_rssi = ap.rssi;
        out->routing_table_size = esp_mesh_get_routing_table_size();
    }
}
