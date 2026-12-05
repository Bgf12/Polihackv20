#pragma once
/*
 * mesh_net: ESP-WIFI-MESH bring-up, root tracking and node -> root messaging.
 * Knows nothing about payload contents.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    /* Root only: a message from a node (including the root itself, see
     * mesh_net_send_to_root). Runs on the mesh_rx task: keep it short. */
    void (*on_root_rx)(const uint8_t from_mac[6], const uint8_t *data, size_t len);
    /* Called when this node becomes root (true) or stops being root (false). */
    void (*on_root_changed)(bool is_root);
    /* Root only: the root got (true) or lost (false) its IP on the router. */
    void (*on_root_ip)(bool has_ip);
} mesh_net_callbacks_t;

typedef struct {
    bool     started;
    bool     connected;     /* has a parent (router for root) */
    bool     is_root;
    bool     has_ip;        /* root only */
    int      layer;
    int8_t   parent_rssi;   /* 0 if unknown */
    int      routing_table_size;
    uint32_t send_ok;
    uint32_t send_fail;
} mesh_net_status_t;

/* Initialise Wi-Fi + mesh. Call once, after nvs_flash_init(). */
esp_err_t   mesh_net_init(const mesh_net_callbacks_t *cb);
esp_err_t   mesh_net_start(void);

/* Send one message toward the root. Non-fatal failure (R6): returns an
 * error code and logs at debug level. On the root, delivers locally. */
esp_err_t   mesh_net_send_to_root(const uint8_t *data, size_t len);

bool        mesh_net_is_root(void);
const char *mesh_net_node_id(void);   /* "node-XXXXXX", valid after init */
void        mesh_net_get_status(mesh_net_status_t *out);
