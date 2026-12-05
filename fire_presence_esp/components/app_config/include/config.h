/*
 * All tunables live here. Credentials live in secrets.h (see
 * secrets.example.h). Later stages add their sections below.
 */
#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#warning "secrets.h not found, using placeholder credentials from secrets.example.h"
#include "secrets.example.h"
#endif

/* ===== Mesh (R1) ======================================================= */
#define MESH_ROUTER_SSID          "fire_and_presence"
#define MESH_ROUTER_PASSWORD      "tudodemit"
#define MESH_CHANNEL              0
#define MESH_ID_BYTES             { 0x77, 0x77, 0x77, 0x77, 0x77, 0x77 }
#define MESH_AP_PASSWORD          "CHANGE_ME_MESH_PW"

#define MESH_AP_AUTHMODE          WIFI_AUTH_WPA2_PSK
#define MESH_MAX_LAYER            6
#define MESH_AP_MAX_CONNECTIONS   6     /* children per node (max 10) */
#define MESH_NONMESH_MAX_CONN     0     /* no plain Wi-Fi stations on the mesh AP */
#define MESH_VOTE_PERCENTAGE      1.0f  /* root election threshold */
#define MESH_AP_ASSOC_EXPIRE_S    10
#define MESH_XON_QSIZE            128
#define MESH_SEND_BLOCK_MS        100   /* max time esp_mesh_send may block (R6) */
#define MESH_RX_BUF_SIZE          512   /* > contract A max (256) */

/* ===== Node ID (R3) ==================================================== */
#define NODE_ID_PREFIX            "node-"
#define NODE_ID_LEN               12    /* "node-XXXXXX" + NUL */

/* ===== BLE scanner (R2) ============================================== */
#define BLE_EXPIRY_S              30    /* count addresses seen in the last N s */
#define BLE_TABLE_SIZE            256   /* fixed table; full -> evict oldest */
#define BLE_SCAN_WINDOW_MS        100   /* radio time for BLE per interval ... */
#define BLE_SCAN_INTERVAL_MS      200   /* ... rest goes to Wi-Fi/mesh (coex) */
#define BLE_EVICT_LOG_EVERY       100   /* rate-limit the "table full" warning */
#define BLE_MS_TO_UNITS(ms)       ((ms) * 1000 / 625)   /* 0.625 ms units */

/* ===== Contract A (mesh payload) ===================================== */
#define CONTRACT_A_MAX_LEN        256    /* enforced in telemetry only */
#define CONTRACT_A_VERSION        1
#define TELEMETRY_MAX_VALUES      16     /* sensor values gathered per report */

/* ===== Gateway / uplink (R5, R11) ===================================== */
#define GW_FALLBACK_IP            "192.168.0.102"  /* beacon (Stage 4a) overrides */
#define GW_UDP_PORT               5005
#define UPLINK_BATCH_MS           500    /* flush a batch after this long ... */
#define UPLINK_DGRAM_TARGET       1200   /* ... or before exceeding this size */
#define UPLINK_ROOM_MAX_LEN       384    /* one mapped room object */
#define UPLINK_MAX_KEY_LEN        32
#define UPLINK_QUEUE_LEN          16     /* contract A messages waiting at root */
#define UPLINK_REPLY_BUF          512
#define UPLINK_POLL_MS            100
#define UPLINK_RETRY_MS           1000
#define UPLINK_STATS_LOG_MS       10000

/* ===== Report loop ===================================================== */
#define REPORT_INTERVAL_MS        3000
#define REPORT_JITTER_MS          300    /* +/- random jitter (R4) */


/* ===== Sensors (R7, R8) ============================================== */
#define SENSOR_MAX_SENSORS        8
#define SENSOR_TICK_MS            100    /* sensor task wake-up granularity */
#define SENSOR_STALE_FACTOR       3      /* value omitted if older than 3 intervals */
#define SENSOR_FAILS_UNHEALTHY    3      /* consecutive failures -> unhealthy */

/* Fake sensor (Stage 3b test only; set to 0 for production) */
#define SENSOR_FAKE_ENABLED       1
#define SENSOR_FAKE_VALUE         21.4f  /* reported as temp_c */
#define SENSOR_FAKE_INTERVAL_MS   2000
#define SENSOR_FAKE_FAIL_EVERY    0      /* >0: every Nth read fails (tests omission) */

/* ===== Tasks: stack sizes (bytes) and priorities (one place) ===========
 * Task           Stack   Prio  Owner
 * mesh_rx        4096    5     mesh_net  (blocks in esp_mesh_recv)
 * main           4096    1     app_main  (init only, then returns)
 * report         4096    3     main.c    (telemetry every REPORT_INTERVAL_MS)
 * sensors        4096    2     main.c    (sensor_registry_sample_all)
 * uplink         4096    4     uplink    (root only; cJSON + UDP, non-blocking)
 * nimble_host    ESP-IDF default (CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE)
 *                        runs ble_scanner's GAP callback; never blocks long
 * Wi-Fi / NimBLE stacks use their ESP-IDF defaults.
 */
#define MESH_RX_TASK_STACK        4096
#define MESH_RX_TASK_PRIO         5
#define REPORT_TASK_STACK         4096
#define REPORT_TASK_PRIO          3
#define SENSOR_TASK_STACK         4096
#define SENSOR_TASK_PRIO          2
#define UPLINK_TASK_STACK         4096
#define UPLINK_TASK_PRIO          4

/* ===== Compile-time checks ============================================= */
_Static_assert(sizeof(MESH_AP_PASSWORD) - 1 >= 8 && sizeof(MESH_AP_PASSWORD) - 1 <= 63,
               "MESH_AP_PASSWORD must be 8..63 characters (WPA2)");
_Static_assert(sizeof(MESH_ROUTER_SSID) - 1 <= 32, "router SSID max 32 bytes");
_Static_assert(sizeof(MESH_ROUTER_PASSWORD) - 1 <= 64, "router password max 64 bytes");
_Static_assert(BLE_SCAN_WINDOW_MS <= BLE_SCAN_INTERVAL_MS, "scan window must be <= interval");
_Static_assert(BLE_SCAN_INTERVAL_MS >= 3 && BLE_SCAN_INTERVAL_MS <= 10240, "BLE scan interval 2.5 ms..10.24 s");
_Static_assert(UPLINK_DGRAM_TARGET + 2 < 1400, "datagram must stay under 1400 bytes");
_Static_assert(MESH_CHANNEL >= 0 && MESH_CHANNEL <= 13, "channel 0 (auto) or 1..13");
