/*
 * All tunables live here. Credentials live in secrets.h (see
 * secrets.example.h). The vision model name lives in vision_model.h.
 */
#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#warning "secrets.h not found, using placeholder credentials from secrets.example.h"
#include "secrets.example.h"
#endif

/* ===== Mesh (R1) ======================================================= */
#define MESH_ROUTER_SSID          SECRET_ROUTER_SSID
#define MESH_ROUTER_PASSWORD      SECRET_ROUTER_PASSWORD
#define MESH_CHANNEL              SECRET_ROUTER_CHANNEL
#define MESH_ID_BYTES             SECRET_MESH_ID
#define MESH_AP_PASSWORD          SECRET_MESH_AP_PASSWORD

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
#define BLE_EXPIRY_S              20    /* rolling TTL: addresses seen in the last N s */
#define BLE_RSSI_MIN_DBM          (-72) /* count only adverts with RSSI above this */
#define BLE_TABLE_SIZE            256   /* fixed table; full -> evict oldest */
#define BLE_SCAN_WINDOW_MS        50    /* radio time for BLE per interval ... */
#define BLE_SCAN_INTERVAL_MS      100   /* ... rest goes to Wi-Fi/mesh (~50 % duty) */
#define BLE_EVICT_LOG_EVERY       100   /* rate-limit the "table full" warning */
#define BLE_MS_TO_UNITS(ms)       ((ms) * 1000 / 625)   /* 0.625 ms units */

/* ===== Camera pins: XIAO ESP32S3 Sense (fixed; no other use allowed) === */
#define CAM_PIN_PWDN              (-1)
#define CAM_PIN_RESET             (-1)
#define CAM_PIN_XCLK              10
#define CAM_PIN_SIOD              40
#define CAM_PIN_SIOC              39
#define CAM_PIN_Y9                48
#define CAM_PIN_Y8                11
#define CAM_PIN_Y7                12
#define CAM_PIN_Y6                14
#define CAM_PIN_Y5                16
#define CAM_PIN_Y4                18
#define CAM_PIN_Y3                17
#define CAM_PIN_Y2                15
#define CAM_PIN_VSYNC             38
#define CAM_PIN_HREF              47
#define CAM_PIN_PCLK              13
#define CAM_XCLK_HZ               20000000

/* ===== Vision (R12, R13, R17) ========================================= */
#define VISION_ENABLED            1
#define VISION_IMG_W              96
#define VISION_IMG_H              96
#define VISION_FB_COUNT           2       /* double buffering, GRAB_LATEST */
#define VISION_WARMUP_FRAMES      30      /* then lock AEC / AWB / AGC */
#define VISION_TARGET_FPS         8
#define VISION_MIN_YIELD_MS       5       /* yield every frame even if behind */
#define VISION_MIN_CONFIDENCE     0.5f   /* also set as ESP-DL score threshold */
#define VISION_FRAME_TIMEOUT_MS   5000    /* no frame for this long -> unhealthy */
#define VISION_MAX_DETECTIONS     16
#define VISION_LOG_MS             1000    /* periodic vision log / centroid log rate */
#define VISION_FPS_SMOOTHING      0.2f    /* EMA weight of the newest frame */

/* ===== DEBUG image capture over HTTP ==================================
 * Breaks the privacy non-goal ("no frames transmitted"): for bring-up only.
 * GET http://<root IP>/capture returns one JPEG taken at request time.
 * Only the mesh root has an IP on the LAN. Set to 0 for deployment. */
#define DEBUG_CAPTURE_HTTP_ENABLED 1
#define DEBUG_HTTP_PORT           80
#define DEBUG_CAPTURE_JPEG_QUALITY 80    /* 1..100 */
#define DEBUG_CAPTURE_TIMEOUT_MS  3000   /* wait for the vision task to deliver */
#define VISION_EI_ARENA_IN_PSRAM  1       /* EI tensor arena in PSRAM (saves internal RAM) */
#define VISION_EI_PSRAM_MIN_BYTES 4096    /* EI blocks this big or larger go to PSRAM */

/* ===== People count source for contract B ============================= */
#define PEOPLE_COUNT_SOURCE_AUTO   0      /* people in view if vision healthy, else BLE */
#define PEOPLE_COUNT_SOURCE_VISION 1      /* people in view only; omit if unhealthy */
#define PEOPLE_COUNT_SOURCE_BLE    2      /* ble_count always */
#define PEOPLE_COUNT_SOURCE       PEOPLE_COUNT_SOURCE_AUTO

/* ===== Contract A (mesh payload) ===================================== */
#define CONTRACT_A_MAX_LEN        256    /* enforced in telemetry only */
#define CONTRACT_A_VERSION        1
#define TELEMETRY_MAX_VALUES      16     /* sensor values gathered per report */

/* ===== Gateway / uplink (R5, R11) ===================================== */
#define GW_FALLBACK_IP            "192.168.0.102"  /* used if no beacon; a beacon overrides */
#define GW_UDP_PORT               5005

/* ===== Gateway discovery (R9) ========================================= */
#define GW_DISCOVERY_PORT         5006
#define GW_SERVICE_NAME           "room-gateway"
#define GW_DISCOVERY_TIMEOUT_S    5      /* no beacon this long -> fallback IP */
#define GW_DISCOVERY_RECV_TIMEOUT_MS 1000
#define GW_BEACON_BUF             512
#define GW_REPLY_TIMEOUT_MS       1000   /* no reply within this -> one "missing" */
#define GW_MISSING_REPLIES_RERESOLVE 5   /* N missing in a row -> re-resolve */
#define UPLINK_BATCH_MS           500    /* flush a batch after this long ... */
#define UPLINK_DGRAM_TARGET       1200   /* ... or before exceeding this size */
#define UPLINK_ROOM_MAX_LEN       384    /* one mapped room object */
#define UPLINK_MAX_KEY_LEN        32
#define UPLINK_QUEUE_LEN          16     /* contract A messages waiting at root */
#define UPLINK_REPLY_BUF          512
#define UPLINK_POLL_MS            100
#define UPLINK_RETRY_MS           1000
#define UPLINK_STATS_LOG_MS       10000

/* ===== Report loop (R4) ================================================ */
#define REPORT_INTERVAL_MS        3000
#define REPORT_JITTER_MS          300    /* +/- random jitter */

/* ===== Sensors (R7, R8) ============================================== */
#define SENSOR_MAX_SENSORS        8
#define SENSOR_TICK_MS            100    /* sensor task wake-up granularity */
#define SENSOR_STALE_FACTOR       3      /* value omitted if older than 3 intervals */
#define SENSOR_FAILS_UNHEALTHY    3      /* consecutive failures -> unhealthy */

/* Fake sensor (Stage 3b test only; set to 0 for production) */
#define SENSOR_FAKE_ENABLED       0      /* off: the DHT11 provides temp_c */
#define SENSOR_FAKE_VALUE         21.4f  /* reported as temp_c */
#define SENSOR_FAKE_INTERVAL_MS   2000
#define SENSOR_FAKE_FAIL_EVERY    0      /* >0: every Nth read fails (tests omission) */

/* DHT11: temp_c + hum_pct. Data pin on XIAO D10 = GPIO9 (not a camera pin).
 * A 4.7-10 k pull-up to 3V3 on the data line is recommended (the internal
 * pull-up is enabled but weak). DHT11 needs >= 1 s between reads. */
#define SENSOR_DHT11_ENABLED      1
#define SENSOR_DHT11_GPIO         9
#define SENSOR_DHT11_INTERVAL_MS  2000

/* ===== Serial JSON telemetry + diagnostics =========================== */
#define SERIAL_JSON_PERIOD_MS     1000
#define DIAG_LOG_PERIOD_MS        30000

/* ===== Tasks: the ONE place for stack sizes, priorities and cores ======
 * Task           Stack   Prio  Core  Owner
 * vision         8192    5     1     camera_vision (capture, inference, count)
 * cam_task       Kconfig  -    1     esp32-camera driver (CONFIG_CAMERA_CORE1)
 * mesh_rx        4096    5     0     mesh_net  (blocks in esp_mesh_recv)
 * uplink         4096    4     0     uplink    (root only; cJSON + UDP, non-blocking)
 * gw_disc        4096    3     0     gateway_discovery (UDP 5006, 1 s recv timeout)
 * httpd          6144    2     0     debug_http (only if DEBUG_CAPTURE_HTTP_ENABLED)
 * report         4096    3     0     main.c    (telemetry every REPORT_INTERVAL_MS)
 * sensors        4096    2     0     main.c    (sensor_registry_sample_all)
 * serial_json    4096    1     0     main.c    (1 s JSON line + diagnostics; only
 *                                    task that may wait on the USB console)
 * main           4096    1     0     app_main  (init only, then returns)
 * nimble_host    IDF default  0     NimBLE (CONFIG_BT_NIMBLE_PINNED_TO_CORE_0)
 * Wi-Fi, lwIP, esp_timer, event loop: core 0 via sdkconfig.defaults
 * Mutexes: ble_scanner table, sensor_registry slots; spinlock: vision snapshot
 * Queues:  uplink (UPLINK_QUEUE_LEN x ~260 B)
 */
#define CORE_NET                  0
#define CORE_VISION               1

#define VISION_TASK_STACK         8192
#define VISION_TASK_PRIO          5
#define MESH_RX_TASK_STACK        4096
#define MESH_RX_TASK_PRIO         5
#define UPLINK_TASK_STACK         4096
#define UPLINK_TASK_PRIO          4
#define DISCOVERY_TASK_STACK      4096
#define DEBUG_HTTP_TASK_STACK     6144
#define DEBUG_HTTP_TASK_PRIO      2
#define DISCOVERY_TASK_PRIO       3
#define REPORT_TASK_STACK         4096
#define REPORT_TASK_PRIO          3
#define SENSOR_TASK_STACK         4096
#define SENSOR_TASK_PRIO          2
#define SERIAL_JSON_TASK_STACK    4096
#define SERIAL_JSON_TASK_PRIO     1

/* ===== Compile-time checks ============================================= */
_Static_assert(sizeof(MESH_AP_PASSWORD) - 1 >= 8 && sizeof(MESH_AP_PASSWORD) - 1 <= 63,
               "MESH_AP_PASSWORD must be 8..63 characters (WPA2)");
_Static_assert(sizeof(MESH_ROUTER_SSID) - 1 <= 32, "router SSID max 32 bytes");
_Static_assert(sizeof(MESH_ROUTER_PASSWORD) - 1 <= 64, "router password max 64 bytes");
_Static_assert(BLE_SCAN_WINDOW_MS <= BLE_SCAN_INTERVAL_MS, "scan window must be <= interval");
_Static_assert(BLE_SCAN_INTERVAL_MS >= 3 && BLE_SCAN_INTERVAL_MS <= 10240, "BLE scan interval 2.5 ms..10.24 s");
_Static_assert(UPLINK_DGRAM_TARGET + 2 < 1400, "datagram must stay under 1400 bytes");
_Static_assert(VISION_TARGET_FPS >= 1 && VISION_TARGET_FPS <= 15, "vision FPS 1..15");
_Static_assert(MESH_CHANNEL >= 0 && MESH_CHANNEL <= 13, "channel 0 (auto) or 1..13");
