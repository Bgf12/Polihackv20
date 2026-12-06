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
#define MESH_XON_QSIZE            16    /* minimum: latest data wins, old packets are not kept
                                           (128 let pending packets eat the internal heap ->
                                           ESP_ERR_MESH_NO_MEMORY) */
#define MESH_RECOVER_RECONNECT_S  10    /* R22: sends failing this long -> drop parent link, rejoin */
#define MESH_RECOVER_RESTART_S    40    /* still failing -> restart the mesh stack (no reboot) */
#define MESH_RECOVER_RETRY_S      10    /* mesh restart failed -> try again this often */
#define MESH_RX_IDLE_POLL_MS      1000  /* rx task poll while the mesh is stopped */
#define MESH_RECOVER_GAP_MS       500   /* pause between stop and start of a recovery step */
#define MESH_HEAP_LOW_BYTES       8192  /* largest free internal block below this -> drop
                                           queued mesh packets before sends start failing */
#define MESH_UPSTREAM_STALE_MAX   4     /* more packets than this still waiting for the parent
                                           when a new one is sent = stalled link: drop them
                                           (normal drain takes milliseconds) */
#define MESH_SEND_BLOCK_MS        100   /* max time esp_mesh_send may block (R6) */
#define MESH_RX_BUF_SIZE          1088  /* > report max (256) and a picture chunk (R20:
                                           CAPTURE_RELAY_CHUNK + header); <= MESH_MPS */
#define MESH_FIND_MAX_NODES       64    /* routing-table entries searched for a node ID */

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
#define BLE_TABLE_IN_PSRAM        1     /* device table in PSRAM (internal RAM is scarce);
                                           falls back to internal RAM without PSRAM */

/* ----- BLE filter (R19): count personal devices, ignore room fixtures ----
 * Layer 1, rules: each advertisement is classified from its content
 * (Apple/Microsoft data, appearance, service UUIDs) as personal, computer,
 * accessory, tag, fixture or unknown. Rules always win over learning.
 * Layer 2, learning (only for "unknown" devices):
 *  - stationary: a fixed-address device present for BLE_LEARN_STATIONARY_S
 *    with steady RSSI is a fixture
 *  - camera: everything unknown heard while the camera has seen 0 people
 *    for BLE_LEARN_EMPTY_S is a fixture (fixed address: learned by address;
 *    rotating address: by a fingerprint of its advertisement layout)
 *  Learned fixtures stay in RAM only and are forgotten after
 *  BLE_LEARN_FORGET_S without being heard (or at reboot).
 * ble_count = what the BLE_COUNT_* switches allow (inclusive mode counts
 * unknown devices that have not been learned as fixtures). */
#define BLE_COUNT_UNKNOWN         1     /* 1 inclusive (default), 0 strict: rule-identified only */
#define BLE_COUNT_COMPUTERS       1     /* laptops/PCs: better a false positive than a miss */
#define BLE_COUNT_ACCESSORIES     0     /* earbuds, headsets, mice: one person would count twice */
#define BLE_COUNT_TAGS            0     /* AirTag, Tile, SmartTag: often left lying in rooms */

/* Learning times. BLE_LEARN_DEMO 1 = short times for a live demo: leave
 * the room for ~20 s and the fixtures are learned. */
#define BLE_LEARN_DEMO            1
#if BLE_LEARN_DEMO
#define BLE_LEARN_EMPTY_S         20    /* camera sees 0 people this long -> learn */
#define BLE_LEARN_STATIONARY_S    60    /* fixed address present + steady this long -> learn */
#define BLE_LEARN_FORGET_S        600   /* learned fixture not heard this long -> forgotten */
#else
#define BLE_LEARN_EMPTY_S         180
#define BLE_LEARN_STATIONARY_S    1800
#define BLE_LEARN_FORGET_S        86400
#endif
#define BLE_LEARN_CAMERA          0     /* 0: no camera-based learning */
#define BLE_LEARN_STATIONARY      1     /* 0: no stationarity learning */
#define BLE_STATIONARY_RSSI_DEV_DB 6    /* "steady": mean RSSI deviation at most this */
#define BLE_LEARNED_MAX           64    /* learned fixed addresses, and as many fingerprints */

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

/* ===== Vision: YOLO11n room person count (R12-R17, v5) ================
 * One picture every VISION_CAPTURE_PERIOD_MS; people visible in it =
 * occupancy. Model choice lives in vision_model.h + sdkconfig.defaults. */
#define VISION_ENABLED            1
#define VISION_FRAMESIZE          FRAMESIZE_VGA  /* 640x480, letterboxed to the 640x640 model input */
#define VISION_RGB565_BIG_ENDIAN  1       /* esp32-camera RGB565 byte order; wrong -> bad colours */
#define VISION_FB_COUNT           1       /* one PSRAM frame; stale frame is discarded before use */
#define VISION_CAMERA_PSRAM_DMA   1       /* DMA straight to PSRAM: saves ~28 KB internal RAM */
#define VISION_CAPTURE_PERIOD_MS  9000    /* start-to-start, the requested 8-10 s */
#define VISION_MIN_YIELD_MS       100     /* minimum sleep if an inference overruns the period */
#define VISION_WARMUP_MS          3000    /* let auto exposure / white balance settle at boot */
#define VISION_LOCK_AUTO_CONTROLS 0       /* 1: freeze AEC/AGC/AWB after warm-up (room light
                                             changes over a day, so auto is the default) */
#define VISION_PERSON_CLASS       0       /* COCO class id of "person" */
#define VISION_MIN_CONFIDENCE     0.5f    /* lower finds more distant people, more false hits */
#define VISION_DUAL_CORE          1       /* esp-dl splits conv layers over both cores; the
                                             core-0 half runs at VISION_TASK_PRIO (lowest) */
#define VISION_HEALTH_TIMEOUT_MS  (3 * VISION_CAPTURE_PERIOD_MS)  /* no result -> unhealthy */
#define VISION_PSRAM_RESERVE      (512 * 1024)  /* PSRAM left for the rest after model load */
#define VISION_MIN_INTERNAL_FREE  (40 * 1024)   /* internal RAM that must stay free for
                                                   Wi-Fi/mesh/BLE after the model loads */

/* ===== Report format (v6: the gateway's room object on both hops) =====
 * {"v":1,"id":"node-11EE94","people_count":4,"ble_count":9,
 *  "sensors":{"temp_c":21.4,"hum_pct":40},"floor":1,
 *  "room_name":"node-11EE94","online":true}
 * The gateway treats people_count as the camera count and falls back to
 * ble_count by itself, but only for nodes that have NEVER sent people_count. */
#define PEOPLE_COUNT_SOURCE_VISION 1      /* camera count; key omitted while unhealthy */
#define PEOPLE_COUNT_SOURCE_BLE    2      /* ble_count also sent as people_count */
#define PEOPLE_COUNT_SOURCE       PEOPLE_COUNT_SOURCE_VISION
#define REPORT_FLOOR_ENABLED      1      /* 0: omit "floor" */
#define REPORT_FLOOR              1      /* initial floor only; the app/dashboard can change it */
#define REPORT_COUNT_MAX          65535  /* gateway range for people_count / ble_count */
#define REPORT_ROOM_NAME_MAX      32     /* bytes, gateway limit */
#define REPORT_ID_MAX             24     /* characters, gateway limit */
#define REPORT_HAZARD_MAX         15     /* characters, gateway limit */
/* "hazard" is never generated: the gateway treats "NONE" as "clear", so a
 * default value would cancel real alarms. The root forwards it only if a
 * future hazard source puts it in the node report. */

/* ===== Node report (mesh payload) ====================================== */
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
#define UPLINK_QUEUE_LEN          16     /* reports waiting at root; full -> oldest dropped */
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

/* Fake sensor (Stage 3b test only; set to 0 for production).
 * Must stay off while DHT11 is on: both report temp_c. */
#define SENSOR_FAKE_ENABLED       0
#define SENSOR_FAKE_VALUE         21.4f  /* reported as temp_c */
#define SENSOR_FAKE_INTERVAL_MS   2000
#define SENSOR_FAKE_FAIL_EVERY    0      /* >0: every Nth read fails (tests omission) */

/* DHT11 temperature + humidity (Stage 3c): temp_c, hum_pct.
 * XIAO pin D10 = GPIO9 (also the SD-slot MOSI on the Sense board: leave the
 * SD slot empty). Needs a 4.7-10 kOhm pull-up to 3V3 (most modules have one).
 * Nodes without a DHT11 just mark it unhealthy and omit the keys (R8). */
#define SENSOR_DHT11_ENABLED      1
#define SENSOR_DHT11_GPIO         9      /* XIAO D10 */
#define SENSOR_DHT11_INTERVAL_MS  2000   /* DHT11 allows at most 1 read/s */
#define SENSOR_DHT11_POWERUP_MS   1500   /* no reads before this uptime */
#define SENSOR_DHT11_START_LOW_MS 20     /* start pulse, datasheet >= 18 ms */
#define SENSOR_DHT11_TIMEOUT_MS   20     /* a frame takes ~5 ms */
#define SENSOR_DHT11_IDLE_US      200    /* level held this long = end of frame */
#define SENSOR_DHT11_GLITCH_NS    1000   /* RMT input filter (max ~3000 ns) */
#define SENSOR_DHT11_BIT_MIN_US   10     /* data high pulse: 26-28 us = 0 ... */
#define SENSOR_DHT11_BIT_MAX_US   100    /* ... 70 us = 1 */
#define SENSOR_DHT11_ONE_THRESH_US 48
#define SENSOR_DHT11_TEMP_MIN_C   (-20.0f)  /* plausibility window */
#define SENSOR_DHT11_TEMP_MAX_C   60.0f

/* Gas sensor: reports gas_mv (calibrated ADC millivolts).
 * PLACEHOLDER hardware: potentiometer between 3V3 and GND, wiper on XIAO
 * D9 = GPIO8 (ADC1 channel 7; also the Sense SD-slot MISO: slot stays empty).
 * A real analog gas sensor output can replace the wiper later (max ~3.1 V). */
#define SENSOR_GAS_ENABLED        1
#define SENSOR_GAS_GPIO           8      /* XIAO D9, must be an ADC1 pin */
#define SENSOR_GAS_INTERVAL_MS    200    /* fast, so SMOKE is noticed quickly (R24) */
#define SENSOR_GAS_SAMPLES        16     /* averaged per read (each takes microseconds) */

/* ===== Hazards (R18): sent as the gateway "hazard" key ================
 * Easy to change: the thresholds below, and HAZARD_RULES (add, remove or
 * reorder lines). A rule RAISES its hazard when the sensor value is >= ON
 * and CLEARS it only when the value drops below OFF (OFF < ON, so a value
 * hovering at the threshold does not flip the alarm every report).
 * - one or more rules active -> the FIRST active rule in the list is sent
 *   (the gateway holds one hazard per room, so list order = priority)
 * - every enabled rule has a fresh reading and none is active -> SAFE
 * - otherwise (a rule's sensor missing or unhealthy, none active) -> the
 *   key is omitted: the gateway keeps its last hazard, so a dead sensor can
 *   never clear a real alarm
 * Names: <= 15 chars; the gateway upper-cases them and treats NONE, OK,
 * CLEAR, SAFE as "no hazard". */
#define HAZARD_ENABLED            1      /* 0: never send "hazard" */
#define HAZARD_SAFE_VALUE         "SAFE"
/* R24: a hazard change (rule raised or cleared, panic, back to SAFE) sends a
 * report at once instead of at the next period, and the root forwards a
 * report with an active hazard without waiting for the batch. Detection is
 * still limited by each sensor's own interval (DHT11 2 s, gas 200 ms). */
#define HAZARD_URGENT_ENABLED     1
#define HAZARD_URGENT_MIN_GAP_MS  1000   /* at most one early report per second */

#define HAZARD_FIRE_ENABLED       1
#define HAZARD_FIRE_ON_C          45.0f  /* DHT11 reads at most ~50 C: keep ON below that */
#define HAZARD_FIRE_OFF_C         42.0f

#define HAZARD_SMOKE_ENABLED      1
#define HAZARD_SMOKE_ON_MV        2000.0f  /* placeholder: pot turned past ~2/3 */
#define HAZARD_SMOKE_OFF_MV       1800.0f

/*              enabled               name     sensor key  raise at            clear below */
/* Panic button: push button from D8 to GND, internal pull-up (press = low).
 * A press sends hazard PANIC_HAZARD_NAME for PANIC_HOLD_S seconds (a new
 * press restarts the time); it outranks every HAZARD_RULES entry and goes
 * out at once (wakes the report task). D8 = GPIO7 = Sense SD-slot SCK: the
 * SD slot stays empty. */
#define PANIC_ENABLED             1
#define PANIC_GPIO                7      /* XIAO D8 */
#define PANIC_HOLD_S              20     /* how long PANIC is sent after a press */
#define PANIC_HAZARD_NAME         "PANIC"
#define PANIC_POLL_MS             20     /* button read period (esp_timer) */
#define PANIC_DEBOUNCE_SAMPLES    3      /* low this many reads in a row = pressed (60 ms) */

#define HAZARD_RULES(X) \
    X(HAZARD_FIRE_ENABLED,  "FIRE",  "temp_c", HAZARD_FIRE_ON_C,   HAZARD_FIRE_OFF_C) \
    X(HAZARD_SMOKE_ENABLED, "SMOKE", "gas_mv", HAZARD_SMOKE_ON_MV, HAZARD_SMOKE_OFF_MV)

/* ===== Serial JSON telemetry + diagnostics =========================== */
#define SERIAL_JSON_PERIOD_MS     1000
#define DIAG_LOG_PERIOD_MS        30000

/* ===== Snapshot on request (R20) ========================================
 * GET http://<root IP>/capture returns ONE fresh JPEG picture to the
 * computer that asked. Nothing is stored or sent anywhere else; no video.
 * Only the mesh root has an IP on the LAN, so only the root answers.
 * NO AUTHENTICATION: anyone on the LAN can see the room. Set 0 to remove. */
#define CAPTURE_HTTP_ENABLED      1
#define CAPTURE_HTTP_PORT         80
#define CAPTURE_HTTP_PATH         "/capture"
#define CAPTURE_JPEG_QUALITY      80      /* 1..100; VGA at 80 is ~30-60 KB */
#define CAPTURE_TIMEOUT_MS        15000   /* the picture waits for a running inference */
/* ?id=<node-id>: the root asks that node over the mesh; the node takes the
 * picture and sends the JPEG back to the root in chunks, the root sends it
 * on to the computer. */
#define CAPTURE_RELAY_CHUNK       1024    /* JPEG bytes per mesh message */
#define CAPTURE_RELAY_MAX_BYTES   (160 * 1024)  /* largest JPEG relayed (PSRAM buffer on the root) */
#define CAPTURE_RELAY_TIMEOUT_MS  (CAPTURE_TIMEOUT_MS + 15000)  /* picture + transfer */
#define CAPTURE_RELAY_SEND_RETRIES 20     /* per chunk, when the mesh queue is full */
#define CAPTURE_RELAY_RETRY_MS    20
#define CAPTURE_RELAY_MAX_PENDING 2       /* pieces in flight to the parent at most */
#define CAPTURE_RELAY_PACE_WAITS  100     /* x RETRY_MS: give up if the link stays stalled 2 s */

/* ===== Watchdogs (R21): a node that hangs or stops sending restarts =====
 * Hang: ESP-IDF task watchdog, reset on timeout (sdkconfig.defaults:
 * CONFIG_ESP_TASK_WDT_PANIC=y, CONFIG_ESP_TASK_WDT_TIMEOUT_S=20). Watched:
 * report, sensors, uplink tasks and both idle tasks (20 s, because one
 * inference keeps both cores busy for seconds).
 * No data: nothing sent for NODE_WD_NO_SEND_S -> log the mesh state and
 * restart. Node: a report accepted by the mesh parent counts. Root: a
 * datagram sent to the gateway counts (so a root that lost the router
 * restarts and the mesh can elect another). Each consecutive no-data
 * restart doubles the limit up to NODE_WD_BACKOFF_MAX_S, so a long router
 * outage does not reboot the mesh every two minutes; the first data sent
 * resets it. */
#define NODE_WD_ENABLED           1
#define NODE_WD_NO_SEND_S         120   /* > mesh (re)join and root election time */
#define NODE_WD_BACKOFF_MAX_S     1800
#define NODE_WD_ROOT_NEEDS_UPLINK 1     /* 0: root restarts only on a hang, never for no data */

/* ===== Tasks: the ONE place for stack sizes, priorities and cores ======
 * Task           Stack   Prio  Core  Owner
 * vision         12288   1     1     camera_vision (model load, capture, YOLO11n);
 *                                    stack in PSRAM (task never writes flash)
 * dl_mc1         2048    =vision 1   esp-dl worker, core-1 half of dual-core conv
 * dl_mc0         2048    =vision 0   esp-dl worker, core-0 half. Takes the caller's
 *                                    priority (1), so on core 0 it only gets time
 *                                    that every networking task leaves idle
 * cam_task       Kconfig  -    1     esp32-camera driver (CONFIG_CAMERA_CORE1)
 * mesh_rx        4096    5     0     mesh_net  (blocks in esp_mesh_recv)
 * uplink         4096    4     0     uplink    (root only; cJSON + UDP, non-blocking)
 * report         4096    3     0     main.c    (telemetry every REPORT_INTERVAL_MS)
 * sensors        4096    2     0     main.c    (sensor_registry_sample_all)
 * serial_json    4096    1     0     main.c    (1 s JSON line + diagnostics; only
 *                                    task that may wait on the USB console)
 * httpd          4096    2     0     capture_http (R20; root only, started at the
 *                                    first root IP; waits for the vision task, which
 *                                    takes and JPEG-encodes the picture)
 * cap_relay      4096    2     0     capture_relay (R20; non-root node, created per
 *                                    picture request, deleted when the JPEG is sent)
 * main           4096    1     0     app_main  (init only, then returns)
 * nimble_host    IDF default  0     NimBLE (CONFIG_BT_NIMBLE_PINNED_TO_CORE_0)
 * Wi-Fi, lwIP, esp_timer, event loop: core 0 via sdkconfig.defaults
 * Mutexes: ble_scanner table, sensor_registry slots, one capture at a time;
 * spinlocks: vision snapshot, capture request hand-off
 * Queues:  uplink (UPLINK_QUEUE_LEN x ~260 B)
 */
#define CORE_NET                  0
#define CORE_VISION               1

#define VISION_TASK_STACK         12288
#define VISION_TASK_PRIO          1   /* must stay the lowest: esp-dl's core-0 worker inherits it */
#define MESH_RX_TASK_STACK        4096
#define MESH_RX_TASK_PRIO         5
#define UPLINK_TASK_STACK         4096
#define UPLINK_TASK_PRIO          4
#define REPORT_TASK_STACK         4096
#define REPORT_TASK_PRIO          3
#define SENSOR_TASK_STACK         4096
#define SENSOR_TASK_PRIO          2
#define SERIAL_JSON_TASK_STACK    4096
#define SERIAL_JSON_TASK_PRIO     1
#define CAPTURE_HTTP_TASK_STACK   4096
#define CAPTURE_HTTP_TASK_PRIO    2   /* below report/uplink/mesh; it only copies bytes */
#define CAPTURE_RELAY_TASK_STACK  4096
#define CAPTURE_RELAY_TASK_PRIO   2   /* exists only while a node serves a picture request */

/* ===== Compile-time checks ============================================= */
_Static_assert(sizeof(MESH_AP_PASSWORD) - 1 >= 8 && sizeof(MESH_AP_PASSWORD) - 1 <= 63,
               "MESH_AP_PASSWORD must be 8..63 characters (WPA2)");
_Static_assert(sizeof(MESH_ROUTER_SSID) - 1 <= 32, "router SSID max 32 bytes");
_Static_assert(sizeof(MESH_ROUTER_PASSWORD) - 1 <= 64, "router password max 64 bytes");
_Static_assert(BLE_SCAN_WINDOW_MS <= BLE_SCAN_INTERVAL_MS, "scan window must be <= interval");
_Static_assert(BLE_SCAN_INTERVAL_MS >= 3 && BLE_SCAN_INTERVAL_MS <= 10240, "BLE scan interval 2.5 ms..10.24 s");
_Static_assert(UPLINK_DGRAM_TARGET + 2 < 1400, "datagram must stay under 1400 bytes");
_Static_assert(!REPORT_FLOOR_ENABLED || (REPORT_FLOOR >= -10 && REPORT_FLOOR <= 99), "gateway floor range -10..99");
_Static_assert(NODE_ID_LEN - 1 <= REPORT_ID_MAX && NODE_ID_LEN - 1 <= REPORT_ROOM_NAME_MAX,
               "node ID must fit the gateway id and room_name limits");
_Static_assert(VISION_CAPTURE_PERIOD_MS >= 5000, "YOLO11n 640 needs seconds per picture");
_Static_assert(VISION_TASK_PRIO <= SERIAL_JSON_TASK_PRIO && VISION_TASK_PRIO < SENSOR_TASK_PRIO,
               "vision must not outrank any core-0 task (its esp-dl worker runs on core 0)");
_Static_assert(!(SENSOR_FAKE_ENABLED && SENSOR_DHT11_ENABLED), "fake and DHT11 sensors both report temp_c");
#define CAM_PIN_FREE(p) ((p) != CAM_PIN_XCLK && (p) != CAM_PIN_SIOD && (p) != CAM_PIN_SIOC && \
    (p) != CAM_PIN_Y9 && (p) != CAM_PIN_Y8 && (p) != CAM_PIN_Y7 && (p) != CAM_PIN_Y6 &&       \
    (p) != CAM_PIN_Y5 && (p) != CAM_PIN_Y4 && (p) != CAM_PIN_Y3 && (p) != CAM_PIN_Y2 &&       \
    (p) != CAM_PIN_VSYNC && (p) != CAM_PIN_HREF && (p) != CAM_PIN_PCLK)
_Static_assert(CAM_PIN_FREE(SENSOR_DHT11_GPIO), "DHT11 pin collides with a camera pin");
_Static_assert(CAM_PIN_FREE(SENSOR_GAS_GPIO), "gas sensor pin collides with a camera pin");
_Static_assert(!(SENSOR_DHT11_ENABLED && SENSOR_GAS_ENABLED) || SENSOR_DHT11_GPIO != SENSOR_GAS_GPIO,
               "DHT11 and gas sensor on the same pin");
_Static_assert(SENSOR_GAS_GPIO >= 1 && SENSOR_GAS_GPIO <= 10, "gas sensor needs an ADC1 pin (GPIO1..10)");
_Static_assert(SENSOR_GAS_SAMPLES >= 1 && SENSOR_GAS_SAMPLES <= 1024, "gas sample count");
/* every hazard rule: OFF below ON (hysteresis), name fits the gateway limit */
#define HAZARD_RULE_CHECK(en, nm, k, on, off)                                        \
    _Static_assert((off) < (on), "hazard rule " nm ": clear-below must be < raise-at"); \
    _Static_assert(sizeof(nm) - 1 <= REPORT_HAZARD_MAX, "hazard name " nm " too long");
HAZARD_RULES(HAZARD_RULE_CHECK)
_Static_assert(sizeof(HAZARD_SAFE_VALUE) - 1 <= REPORT_HAZARD_MAX, "HAZARD_SAFE_VALUE too long");
_Static_assert(sizeof(PANIC_HAZARD_NAME) - 1 <= REPORT_HAZARD_MAX, "PANIC_HAZARD_NAME too long");
_Static_assert(!PANIC_ENABLED || CAM_PIN_FREE(PANIC_GPIO), "panic button pin collides with a camera pin");
_Static_assert(!PANIC_ENABLED || ((!SENSOR_DHT11_ENABLED || PANIC_GPIO != SENSOR_DHT11_GPIO) &&
                                  (!SENSOR_GAS_ENABLED || PANIC_GPIO != SENSOR_GAS_GPIO)),
               "panic button shares a pin with a sensor");
_Static_assert(HAZARD_URGENT_MIN_GAP_MS >= SENSOR_TICK_MS && HAZARD_URGENT_MIN_GAP_MS < REPORT_INTERVAL_MS,
               "urgent hazard gap must be between one sensor tick and one report period");
_Static_assert(PANIC_HOLD_S >= 1 && PANIC_POLL_MS >= 10 && PANIC_DEBOUNCE_SAMPLES >= 1, "panic button timing");
_Static_assert(MESH_CHANNEL >= 0 && MESH_CHANNEL <= 13, "channel 0 (auto) or 1..13");
_Static_assert(BLE_LEARN_EMPTY_S > 0 && BLE_LEARN_STATIONARY_S > BLE_EXPIRY_S,
               "learning times: stationary must exceed the BLE TTL");
_Static_assert(BLE_LEARN_FORGET_S > BLE_LEARN_STATIONARY_S && BLE_LEARN_FORGET_S > BLE_LEARN_EMPTY_S,
               "a learned fixture must outlive the time it took to learn");
_Static_assert(CAPTURE_JPEG_QUALITY >= 1 && CAPTURE_JPEG_QUALITY <= 100, "JPEG quality 1..100");
_Static_assert(CAPTURE_HTTP_TASK_PRIO < REPORT_TASK_PRIO, "picture requests must not delay reports");
_Static_assert(NODE_WD_NO_SEND_S >= 4 * REPORT_INTERVAL_MS / 1000 && NODE_WD_BACKOFF_MAX_S >= NODE_WD_NO_SEND_S,
               "no-data limit must cover several report periods; max >= base");
_Static_assert(CAPTURE_RELAY_MAX_PENDING < MESH_UPSTREAM_STALE_MAX,
               "picture pieces in flight must stay below the stale-flush threshold");
_Static_assert(MESH_XON_QSIZE >= 16, "ESP-MESH minimum");
_Static_assert(MESH_RECOVER_RECONNECT_S < MESH_RECOVER_RESTART_S && MESH_RECOVER_RESTART_S + 20 < NODE_WD_NO_SEND_S,
               "recovery steps must come before the watchdog reboot");
_Static_assert(BLE_LEARNED_MAX >= 1 && BLE_LEARNED_MAX <= 255, "learned table size");
