# Project: room occupancy nodes (camera + BLE + sensors) over ESP-WIFI-MESH, reporting to the Room Gateway

Spec version v6 (2026-12-05). This file describes the project as it is
built now; the history is condensed at the end. Firmware lives in
`fire_presence_esp/`, every tunable in
`fire_presence_esp/components/app_config/include/config.h`.

## Goal and working principle

Each node is one room. It reports how many people are in that room, how many
BLE devices are nearby, and the room's temperature and humidity, every 3 s.

- **Camera (main people count):** every 9 s the node takes one 640x480
  picture of the whole room and runs YOLO11n (esp-dl, COCO, INT8) on it.
  The number of "person" detections is the room's `people_count`. The
  picture is released right after inference. The only way a picture
  leaves the chip: one JPEG per explicit request to
  `http://<root IP>/capture?id=<node-id>` (R20), relayed over the mesh.
- **BLE (personal-device estimate):** a passive NimBLE scan hears every
  advertiser above -72 dBm in the last 20 s. A filter keeps phones,
  watches, laptops and unidentified devices, and drops room fixtures (TVs,
  beacons, thermostats), earbuds and tags: rules read the advertisement,
  learning catches the rest (fixtures heard while the camera sees an empty
  room, or that never move). The result is `ble_count`. Still an estimate:
  silent phones are missed, rotating addresses can double-count.
- **Sensors:** a DHT11 on pin D10 gives `temp_c` and `hum_pct` every 2 s,
  and a gas sensor on D9 gives `gas_mv` every 200 ms (placeholder hardware: a
  potentiometer), through a pluggable sensor registry.
- **Hazards:** configurable threshold rules turn sensor values into the
  gateway's `hazard` key: `FIRE` (temperature too high), `SMOKE` (gas
  sensor too high), otherwise `SAFE`.
- **Network:** nodes form an ESP-WIFI-MESH. Every node sends its report to
  the mesh root. The root validates each report and forwards the reports,
  batched as JSON arrays, over UDP to the Room Gateway on the building LAN
  (192.168.0.102:5005).
- **Both cores:** core 0 runs networking, BLE, sensors and reporting;
  core 1 runs the camera and inference. Inference also borrows core 0, but
  only at the lowest priority, so it can never slow mesh or BLE down.

```
node:  camera --YOLO11n--------> people_count ┐
       BLE scan --rules+learn--> ble_count    │
       DHT11, gas -------------> sensors      ├-> report (every 3 s) --mesh--> root
       sensors --HAZARD_RULES--> hazard       ┘
       panic button (D8) ------> hazard PANIC (20 s, outranks rules)
root:  reports from all nodes (incl. itself) -> validate -> batch -> UDP -> gateway
```

## Environment (pinned)

- PlatformIO Core 6.2.0, platform `espressif32@6.13.0`,
  `framework-espidf@3.50503.0` = **ESP-IDF v5.5.3** (pinned in platformio.ini)
- Board: Seeed Studio XIAO ESP32S3 Sense (8 MB flash, 8 MB octal PSRAM,
  U.FL antenna). Camera module: **OV3660** on the current boards (the
  firmware also works with the OV2640 the Sense originally shipped with)
- Framework: ESP-IDF only (esp_mesh is required). NimBLE host from ESP-IDF,
  not NimBLE-Arduino, not Bluedroid. No Arduino
- Language: C. C++ only in `camera_vision/vision_infer.cpp` (esp-dl
  wrapper) behind an `extern "C"` header
- Same firmware on every node; no per-board configuration. A node without a
  camera, a DHT11 or PSRAM still works and simply omits those values
- Credentials: `components/app_config/include/secrets.h` (git-ignored; copy
  from `secrets.example.h`): router SSID/password/channel, mesh ID, mesh AP
  password
- Key build settings (`sdkconfig.defaults`; after editing it, delete the
  generated `sdkconfig.seeed_xiao_esp32s3`):
  - CPU 240 MHz, flash QIO 80 MHz 8 MB, octal PSRAM 80 MHz
  - `partitions.csv`: nvs, phy_init, one 7 MB factory app (code + embedded
    model, about 5.5 MB used), no OTA
  - default cache sizes (16 KB I / 32 KB D) with 64-byte data cache lines.
    Larger caches cost ~48 KB internal RAM and made BLE init fail
  - task watchdog 20 s and it RESETS the chip (CONFIG_ESP_TASK_WDT_PANIC,
    R21; one inference keeps both cores busy for seconds)
  - Wi-Fi, lwIP, esp_timer, NimBLE host pinned to core 0; camera driver
    task on core 1
  - YOLO11n 640 model selected and embedded in flash rodata
    (`CONFIG_FLASH_COCO_DETECT_YOLO11N_S8_V1`, `..._MODEL_IN_FLASH_RODATA`)
- Components from the registry (`idf_component.yml` in camera_vision):
  `espressif/esp32-camera ~2.2.0`, `espressif/coco_detect ~0.4.3` (pulls
  `espressif/esp-dl`)
- `tools/pio_espdl_model.py` (PlatformIO extra script) does two things
  PlatformIO's ESP-IDF builder skips: packs the YOLO model into
  `coco_detect.espdl.S`, and links esp-dl's prebuilt `libfbs_model.a`
- Build quirks: after adding a source file to any component (e.g.
  `components/sensor_drivers/`) or changing a component's CMakeLists.txt
  (e.g. PRIV_REQUIRES) run `pio run -t clean` once; PlatformIO
  does not re-run CMake configure on its own, and the link then fails with
  undefined references.
  On Windows, nothing may hold a folder inside `managed_components/` open
  during a build (`WinError 145`), or esp-dl ends up half-deleted; then
  delete that folder and do a clean build
- Upload: `pio run -t upload -t monitor` (writes about 5.5 MB)

## Pins

- Camera (fixed by the Sense board, defined only in config.h, no other use):
  PWDN -1, RESET -1, XCLK 10, SIOD 40, SIOC 39, Y9 48, Y8 11, Y7 12, Y6 14,
  Y5 16, Y4 18, Y3 17, Y2 15, VSYNC 38, HREF 47, PCLK 13
- DHT11 data: D10 = GPIO9, 4.7-10 kOhm pull-up to 3V3. GPIO9 is also the
  Sense SD-slot MOSI: the SD slot stays empty
- Gas sensor (placeholder: potentiometer 3V3-GND, wiper): D9 = GPIO8 =
  ADC1 channel 7 (also the SD-slot MISO). Input max ~3.1 V (12 dB
  attenuation); a 5 V gas module needs a divider
- Panic button (R23): D8 = GPIO7 to GND, internal pull-up, press = low
  (also the SD-slot SCK)
- Compile-time checks reject a sensor or panic pin that collides with a
  camera pin, two users of one pin, and a gas pin that is not ADC1

## Functional requirements

Status: [done] built and running on hardware, [built] built but not yet
confirmed on hardware, [todo] not built yet.

R1. [done] Mesh: ESP-WIFI-MESH tree, self-organizing, any node may become
    root. Root connects to the router (2.4 GHz, WPA2-PSK). Mesh ID, channel,
    max layers (6), children per node (6) and passwords in config.h /
    secrets.h. The root calls `esp_mesh_post_toDS_state()` when it gets or
    loses its IP.
R2. [done] BLE: NimBLE observer, passive scan, 50 ms window every 100 ms
    (~50 % duty, config.h), duplicates not filtered so last-seen times
    refresh. Only advertisements above -72 dBm count. A device is present
    while heard within the last 20 s (rolling TTL). Fixed table of 256
    entries (in PSRAM), full -> evict oldest. Addresses stay in RAM only.
    ble_count = the present devices that pass the R19 filter.
R3. [done] Node ID from the factory MAC: "node-XXXXXX" (last 3 bytes,
    uppercase hex).
R4. [done] Each node sends one report toward the root every 3 s +/- 300 ms
    random jitter (gateway marks a room stale after 15 s).
R5. [done] Uplink (root only, own task): validates each report, batches
    reports into one JSON array per datagram, flushed after 500 ms or before
    exceeding 1200 bytes (hard limit 1400; the gateway reads max 1472),
    sends over UDP to 192.168.0.102:5005. Starts when the node is root AND
    has an IP; stops cleanly (socket closed, batch and queue dropped) when
    either goes away. The root's own report takes the same path. Transport
    is swappable behind the uplink API.
R6. [done] Failed sends (no parent, no route, queue full, sendto error) are
    normal: logged at low severity, never crash or block.
    Latest data wins, no backlog (user 2026-12-06, after
    ESP_ERR_MESH_NO_MEMORY on a stalled node): mesh queue MESH_XON_QSIZE
    16 (ESP-MESH minimum; was 128, which let pending packets use up the
    internal heap). Before each send to the root, if more than
    MESH_UPSTREAM_STALE_MAX (4) packets still wait for the parent, they are
    flushed (esp_mesh_flush_upstream_packets: own and forwarded, all older
    than the new one); on ESP_ERR_MESH_NO_MEMORY / QUEUE_FULL the queue is
    flushed and the new packet sent once more. Root uplink queue full ->
    the OLDEST report is dropped. Reports must stay MESH_TOS_P2P (ESP-MESH
    requires it toward the root), so hop retransmission stays.
R7. [done] Sensors: one interface (name, init, read -> named values, own
    sample interval), enabled per sensor in config.h. Reads run on their own
    task. Current set: DHT11 (temp_c, hum_pct), gas (gas_mv: averaged,
    eFuse-calibrated ADC millivolts; no calibration -> sensor off, never a
    raw guess). A fake constant sensor
    exists for tests (SENSOR_FAKE_ENABLED, off; it also reports temp_c, so a
    compile-time check forbids both at once).
R8. [done] Reports carry the latest value of every enabled, healthy,
    non-stale sensor under "sensors". Failed (3 reads in a row), missing or
    stale (older than 3 intervals) sensors are omitted. Never a fake value.
R9. [todo] Gateway discovery: learn the gateway IP from its UDP beacon on
    port 5006 (match "service":"room-gateway", use the "ip" field, not the
    packet source); fall back to 192.168.0.102 if no beacon in
    GW_DISCOVERY_TIMEOUT_S; re-resolve when the beacon IP changes or after
    N consecutive missing replies. No mDNS. Today the fallback IP is used
    always.
R10. [todo] Offline children: the root tracks each child's last report
    (fixed table, <= 32 entries). A child silent for 10 s gets one
    {"id":"node-XXXXXX","online":false}; normal reports resume when it
    returns. Not built: today a silent child goes stale at the gateway after
    15 s on its own.
R11. [done] Gateway replies are read without blocking (non-blocking socket).
    {"ok":false,...} is logged at low severity; missing replies are counted
    for diagnostics; nothing waits for a reply.
R12. [done] Vision capture (core 1): esp32-camera, VGA 640x480 RGB565
    (big-endian), one frame buffer in PSRAM, camera DMA straight into PSRAM
    (PSRAM DMA mode). One picture every 9 s start to start (8-10 s
    requested). The frame queued since the last cycle is discarded, so each
    picture is fresh. Auto exposure/gain/white balance stay on (room light
    changes over a day); locking after the 3 s boot warm-up is a config
    switch.
R13. [done] Vision inference: esp-dl YOLO11n COCO 640x640 INT8
    (espressif/coco_detect), letterboxed from 640x480. people_count = number
    of "person" boxes (COCO class 0) with score >= 0.5. Inference time is
    measured and logged per picture. Model choice lives only in
    vision_model.h + sdkconfig.defaults.
R14. [done] Dual-core inference: esp-dl's multi-core runtime splits conv
    layers between worker tasks on core 0 and core 1. The workers take the
    caller's priority, so the vision task runs at priority 1, the lowest
    application priority: the core-0 worker only uses time that Wi-Fi, mesh,
    NimBLE, uplink, report and sensor tasks leave idle.
R15. [done] Occupancy = persons in the latest picture. No tracking, no
    entries/exits (at 0.1 pictures per second nobody can be followed).
R16. [done] Shared state: vision publishes {occupancy, inference_ms, frames,
    age_ms, state, state_ms, detail, healthy} through a snapshot behind a
    spinlock; readers never hold it for more than a few microseconds.
R17. [done] Vision health: vision is unhealthy, and people_count is omitted
    from reports, when: the camera or PSRAM is missing, the model cannot
    load (not enough PSRAM, or less than 40 KB internal RAM left after
    loading, in which case the model is unloaded again), or no picture was
    analysed successfully in the last 3 periods (27 s). One failed picture
    keeps the previous count. BLE, sensors and mesh keep working regardless.
R18. [built] Hazards: rules in config.h (HAZARD_RULES: enabled, name,
    sensor key, raise-at, clear-below). Defaults: FIRE when temp_c >= 45
    (clears below 42), SMOKE when gas_mv >= 2000 (clears below 1800). Each
    rule latches until its value drops below clear-below (hysteresis).
    Evaluated on every report (and previewed every sensor tick, R24) from the same sensor values the report
    carries. Result: the first active rule in list order (= priority, the
    gateway holds one hazard per room); "SAFE" when every enabled rule has a
    fresh reading and none is active; otherwise the key is omitted (the
    gateway keeps the last hazard, so a dead sensor never clears an alarm,
    and an active alarm keeps being sent while its sensor is silent).
R19. [built] BLE personal-device filter (user decisions 2026-12-05):
    Layer 1, rules (ble_classify.c), per advertisement: Apple Continuity
    types (Nearby Info, Handoff, ... = personal; AirPlay target, HomeKit,
    iBeacon = fixture; AirPods = accessory; Find My = tag), Microsoft CDP
    device type (phone = personal, PC/laptop = computer, Xbox/IoT =
    fixture; Swift Pair = accessory), appearance category, 16-bit service
    UUIDs (Fast Pair = accessory, Eddystone = fixture, Tile = tag, ...).
    An address keeps the highest category seen (personal > computer >
    fixture > accessory > tag > unknown).
    Layer 2, learning (ble_filter.c), only for "unknown" devices, RAM only:
    camera: while the camera is healthy and sees 0 people for
    BLE_LEARN_EMPTY_S, every unknown device heard is learned as a fixture;
    stationary: a fixed-address device present for BLE_LEARN_STATIONARY_S
    with RSSI deviation <= 6 dB is learned. Fixed addresses are learned by
    address, rotating ones by a fingerprint of the advertisement layout
    (company, message types, UUIDs, appearance; not payload, not address).
    Up to 64 of each; forgotten after BLE_LEARN_FORGET_S unheard. Rules
    always win: a rule-identified phone is never learned away.
    ble_count (inclusive, default) = personal + computer + unknown not
    learned. Accessories (earbuds) and tags are not counted (switches).
    BLE_LEARN_DEMO 1 shortens the times to 20 s / 60 s / 10 min.
R20. [built] Picture on request (user request 2026-12-05): GET
    http://<root IP>/capture?id=<node-id> (port 80, CAPTURE_HTTP_*) returns
    ONE fresh JPEG from that node's camera to the requesting computer; no
    id, or the root's own id = the root's camera. No video, no extra
    pictures, nothing stored, logged or sent elsewhere; every copy is freed
    after the transfer. Only the root has a LAN IP and runs the server
    (started at its first IP, from the report task; keeps running).
    Relay (capture_relay): the root looks the id up in the mesh routing
    table (404 if absent), sends a REQ; the node creates a short-lived task
    (4 KB, deleted afterwards) that takes the picture and sends it back in
    1 KB DATA chunks, paced to at most CAPTURE_RELAY_MAX_PENDING (2) in
    flight so a picture never fills the mesh queue (12-byte header: magic 0xCA, type, request id, total,
    offset), or an ERR with its esp_err_t. Binary relay messages start
    with 0xCA, never '{', so main.c routes them apart from JSON reports.
    The root reassembles in order into a 160 KB PSRAM buffer; a missing or
    out-of-order chunk, a foreign or stale request id fail cleanly (503/504,
    never a broken picture). One relay at a time; timeout 30 s.
    Mesh receive buffer 1088 B (was 512) to carry a chunk.
    On every node the vision task takes the picture (it stays the only
    camera user): at once when idle, after the running inference otherwise
    (wait up to CAPTURE_TIMEOUT_MS 15 s, then 503). One request at a time;
    a requester that times out leaves cleanly. Wake-up uses a semaphore,
    not a task notification (esp-dl's workers use notifications on the
    vision task). Normal counting continues unchanged. No authentication.
    CAPTURE_HTTP_ENABLED 0 compiles it out completely.
R21. [built] Watchdogs (user request 2026-12-06: nodes sometimes crash or
    fall off the mesh). (1) Hang: the ESP-IDF task watchdog now resets the
    chip (it only printed before): report, sensors and uplink tasks are
    subscribed, plus both idle tasks; timeout 20 s. Crashes already reboot
    (panic -> reboot). (2) No data (node_watchdog, checked by the report
    task): a node restarts when it has sent nothing for NODE_WD_NO_SEND_S
    (120 s). Node: a report accepted by its mesh parent counts. Root: a
    datagram sent to the gateway counts (NODE_WD_ROOT_NEEDS_UPLINK), so a
    root without router or IP restarts and another node can become root.
    A root role change restarts the clock. Consecutive no-data restarts
    double the limit up to NODE_WD_BACKOFF_MAX_S (30 min), so a long router
    outage does not reboot the mesh every 2 min; the first data sent
    resets it. The restart counter lives in RTC no-init memory (survives a
    restart, not a power cycle). Every boot logs why the previous run ended
    (power on, crash, task watchdog, no-data watchdog, brownout, ...).
R22. [built] Mesh recovery before reboot (user request 2026-12-06:
    ESP_ERR_MESH_NO_MEMORY still occurs after a while). mesh_net_check_health()
    runs every report period on non-root nodes:
    early: largest free internal block < MESH_HEAP_LOW_BYTES (8 KB) ->
      log memory state, drop queued upstream packets;
    sends to the root failing (any error, also "no parent"):
      at once: log internal free / largest block / minimum, pending packets
      per queue, parent RSSI, layer, last error (tells what ran out);
      10 s (MESH_RECOVER_RECONNECT_S): drop queued packets and the parent
      link (esp_mesh_disconnect / connect), rejoin, maybe to a better parent;
      40 s (MESH_RECOVER_RESTART_S): restart the mesh stack (esp_mesh_stop,
      esp_mesh_init again (stop also de-initialises the mesh on IDF 5.5),
      mesh_configure(), esp_mesh_start): frees all mesh queues and buffers
      without a reboot (camera, BLE learning, sensors keep running); a
      failed restart is retried every MESH_RECOVER_RETRY_S (10 s); while
      the mesh is down the rx task polls only every 1 s (each poll makes
      the library log "mesh is not inited");
      120 s: the R21 no-data watchdog reboots (last resort).
    The first successful send resets the ladder ("sending works again").
R23. [built] Panic button (user request 2026-12-06): push button on D8
    (GPIO7) to GND, internal pull-up. Read every PANIC_POLL_MS (20 ms) by
    an esp_timer (no ISR), pressed = low for PANIC_DEBOUNCE_SAMPLES (3)
    reads in a row. A press makes the hazard PANIC_HAZARD_NAME ("PANIC")
    for PANIC_HOLD_S (20 s, configurable); a new press restarts the time;
    holding the button does not extend it; a button held at boot is not a
    press. PANIC outranks every HAZARD_RULES entry (the rules keep being
    evaluated so their latches stay current). The press wakes the report
    task, so the PANIC report goes out at once, not at the next 3 s tick.
    Afterwards the normal R18 result follows (SAFE clears it at the gateway;
    if a hazard sensor has no fresh reading the key is omitted and the
    gateway keeps PANIC). PANIC_ENABLED 0 removes it.
R24. [built] Hazard changes are sent at once (user request 2026-12-06).
    Node: after every sensor tick (100 ms) the sensor task asks
    telemetry_hazard_changed(): hazard_preview() (same result as
    hazard_evaluate, latches untouched) plus the panic override, compared
    with the hazard of the last report built. A change (raised, cleared,
    FIRE<->SMOKE, PANIC start/end, back to SAFE; an omitted hazard never
    counts) wakes the report task, which sends a full report at once and
    then waits a normal period. At most one early report per
    HAZARD_URGENT_MIN_GAP_MS (1 s); the check is level-based, so a change
    inside the gap goes out right after it. Telemetry guards the hazard
    latches with a spinlock (report task and sensor task both use them).
    Root: a report whose hazard is an active alarm (anything but the
    gateway's clear values SAFE/NONE/OK/CLEAR/empty) flushes the uplink
    batch at once instead of after UPLINK_BATCH_MS. Detection is still
    bounded by each sensor's interval: gas 200 ms (was 1 s), DHT11 2 s.
    HAZARD_URGENT_ENABLED 0 restores period-only sending.

## Report format (frozen: do not change without asking)

One format on both hops, node -> root and root -> gateway. It is the Room
Gateway's room object. The root sends a JSON array of these per datagram.

```
{"v":1,"id":"node-11EE94","people_count":4,"ble_count":9,
 "sensors":{"temp_c":21.4,"hum_pct":40},"floor":1,
 "room_name":"node-11EE94","online":true}
```

Gateway key table (from the user, 2026-12-05):

| Key | Type | Req. | Aliases | Range / format | Gateway behaviour |
|---|---|---|---|---|---|
| id | string or int | yes | room_id, node_id | <= 24 printable chars, no spaces/quotes | "node-" + 1-7 hex digits -> room_id = that hex value; a number is used as is; other strings are hashed |
| v | int | no | | | schema version, ignored |
| people_count | int | no | people | 0-65535, clamped | the camera count; what the API reports as people_count |
| ble_count | int | no | | 0-65535, clamped | used as the people count only if this node has NEVER sent people_count |
| sensors.temp_c | number | no | temp_c (top level) | -100 to 200 °C | stored as room temperature; out of range ignored |
| sensors.* (other) | any | no | | | ignored |
| floor | int | no | | -10 to 99 | initial floor only, until assigned in the app/dashboard; creates the floor if one of 6 slots is free |
| hazard | string or null | no | | <= 15 chars | upper-cased, space/- -> _. "NONE", "OK", "CLEAR", "SAFE", "", null, false = no hazard. Any active hazard: room BLOCKED, building CRITICAL_<HAZARD> |
| room_name | string | no | name | <= 32 bytes UTF-8 | initial display name only, until renamed in the app/dashboard |
| online | bool | no | | | false marks the room stale at once; omitted = true |
| any other key | any | no | | | ignored |

Firmware rules for this format:

- Node (telemetry): `v`, `id`, `ble_count`, `sensors` (possibly `{}`),
  `room_name` (= node ID), `online:true` always; `people_count` only while
  vision is healthy (PEOPLE_COUNT_SOURCE_VISION, default) or always = ble_count
  (PEOPLE_COUNT_SOURCE_BLE, for camera-less deployments); `floor` =
  REPORT_FLOOR (1) when REPORT_FLOOR_ENABLED; `hazard` per R18
- Never a BLE guess or a fake 0 in people_count under VISION: sending one
  would switch off the gateway's own BLE fallback for that node
- `hazard` = "PANIC" for PANIC_HOLD_S after a panic button press (R23),
  otherwise R18
- `hazard` (R18, user request 2026-12-05): "SAFE" clears alarms at the
  gateway, so it is sent ONLY when every enabled hazard sensor has a fresh
  reading below its threshold; never as a default. Hazard names <= 15
  chars (compile-time check). The hazard is never dropped for size
- Sensor keys carry their unit (temp_c, hum_pct, pressure_hpa, ...), stay
  nested under "sensors", match [A-Za-z0-9_]{1,32}, and are never renamed
  once released (add a new key instead)
- Max node report: 256 bytes, enforced only in telemetry; if exceeded,
  sensor values are dropped first, never the other keys
- Root (uplink): requires a valid `id` ("node-" + exactly 6 hex digits) and
  `ble_count`, clamps counts, re-emits only the keys above (floor, hazard,
  room_name only if valid, sensors only numeric with valid keys), defaults
  online to true, drops sensors first if one room exceeds 384 bytes
- Receivers ignore unknown keys

Gateway facts to design around: 32-room table (a full table replaces the
longest-stale room); stale after 15 s without a report; a stale room keeps
its last hazard; UDP replies go to the sender's source port; no
authentication on ingest.

## Non-goals (do NOT build these)

- No BLE address storage or transmission beyond RAM; counts only
- No images, frames, crops or embeddings stored, logged or transmitted,
  except R20: one JPEG per explicit HTTP request, sent only to the
  requester. No video or picture streams, no storage. Otherwise only the
  count (and, at debug log level, box corners and scores) leaves the
  vision component. No face recognition, no identification
- No OTA, no provisioning UI, no encryption beyond mesh/Wi-Fi defaults
- No server, gateway or phone app code
- No sensor-specific logic outside its own driver
- No dynamic sensor discovery (compile-time config only)
- No HTTP/SSE/MQTT/mDNS client; only UDP 5005 ingest and UDP 5006 discovery
  (no DELETE /api/room or any other gateway endpoint). The only server is
  the R20 picture endpoint (GET /capture)
- No model training (the stock COCO model is used)
- No Arduino framework, no Bluedroid, no NimBLE-Arduino

## Architecture

Components (each with a .h API, no cross-includes of internals):

| Component | API | Role |
|---|---|---|
| app_config | config.h, secrets.h | all tunables, pins, task table, compile-time checks |
| mesh_net | init, start, send_to_root, send_to_node, find_node, is_root, node_id, get_status | Wi-Fi + mesh, root tracking, callbacks on_root_rx / on_node_rx / on_root_changed / on_root_ip; knows nothing about payloads |
| ble_scanner | init, start, get_count, get_stats, set_room_empty | NimBLE passive observer; ble_classify.c (R19 rules) and ble_filter.c (table + learning) are pure logic, host-testable |
| sensor_registry | register, sample_all, get_latest | holds drivers, health, latest values; slow sensors never block get_latest |
| sensor_drivers | one .c per sensor (sensor_dht11.c, sensor_gas.c, sensor_fake.c) | implement sensor_driver_t |
| hazard | evaluate(values, n), preview(values, n) | R18 rules -> hazard string; preview leaves the latches alone (R24); pure logic, host-testable, used by telemetry |
| panic_button | init(on_press), active | R23: D8 button, esp_timer poll + debounce; telemetry turns it into hazard PANIC |
| telemetry | build_report(buf, len), hazard_changed() | builds the node report (format above) from mesh_net, ble_scanner, registry, camera_vision; hazard_changed() lets the sensor task wake the report task (R24) |
| uplink | init, set_active, submit | root only: validate, batch, UDP send, read replies |
| capture_http | start | R20: esp_http_server, GET /capture[?id=] -> local camera or capture_relay |
| capture_relay | is_msg, fetch, on_root_rx, on_node_rx | R20: picture REQ/DATA/ERR protocol over the mesh, both sides |
| camera_vision | init, start, get_snapshot, state_name, capture_jpeg | camera + esp-dl YOLO11n (vision_infer.cpp, vision_model.h) |
| centroid_tracker | init, update, get_counts | pure logic, host-tested; UNUSED since v5, kept for a possible doorway mode |
| node_watchdog | init, subscribe, feed, data_sent, check | R21: task watchdog subscription, no-data restart with back-off, boot reason log |
| gateway_discovery | init, get_ip, notify_failure | [todo] R9 |
| src/main.c, sensor_table.c | | wiring, report task, sensor task, serial JSON task; the sensor registry table |

Rules:

- Adding a sensor = one driver file, one entry in `src/sensor_table.c`, one
  `SENSOR_<NAME>_ENABLED` switch in config.h, nothing else. Pins in config.h.
  Sensors sharing a bus: one component owns the bus. Analog: ADC1 only
- Timing-critical sensor protocols use a peripheral (the DHT11 uses RMT RX),
  never a busy-wait or disabled interrupts
- No blocking delay() and no busy-wait anywhere: vTaskDelay, queues,
  notifications, timers. ESP_ERROR_CHECK only during init
- All tunables in config.h or Kconfig; no magic numbers in logic
- Tasks, stacks, priorities, cores, mutexes and queues are documented in
  ONE place: the task table in config.h. Summary:

| Task | Core | Prio | Notes |
|---|---|---|---|
| Wi-Fi, lwIP, esp_timer, NimBLE host | 0 | IDF | system |
| mesh_rx | 0 | 5 | blocks in esp_mesh_recv |
| uplink | 0 | 4 | root only; task watchdog |
| report | 0 | 3 | every 3 s; task watchdog; runs the no-data check (R21) |
| sensors | 0 | 2 | sample_all every 100 ms tick; task watchdog |
| serial_json | 0 | 1 | only task allowed to wait on the USB console |
| httpd | 0 | 2 | R20 picture server, root only; JPEG encoding runs on the vision task |
| cap_relay | 0 | 2 | R20, non-root node, exists only while it sends a picture (4 KB) |
| vision | 1 | 1 | model load, capture, inference; stack 12 KB in PSRAM |
| dl_mc0 / dl_mc1 | 0 / 1 | = vision (1) | esp-dl dual-core workers |
| cam_task | 1 | driver | esp32-camera |

- The vision priority must stay the lowest (compile-time check), because
  esp-dl's core-0 worker inherits it

### Memory rules (internal RAM is the bottleneck)

Measured on hardware (before the PSRAM DMA and PSRAM-stack fixes): after
mesh + NimBLE + camera + tasks ~78 KB internal RAM was free, and loading
YOLO11n took ~41 KB more, because esp-dl allocates its layers with
`heap_caps_malloc(MALLOC_CAP_DEFAULT)`, which tries internal RAM first. The
two fixes freed ~40 KB, and vision now runs. Rules that keep it working:

- Boot order: camera init first (its DMA wants internal RAM before Wi-Fi),
  then mesh + BLE, and only then the vision task loads the model. Loading
  in parallel with Wi-Fi/BLE init made the BLE controller fail
- Camera in PSRAM DMA mode: no 30 KB internal bounce buffer
- Vision task stack in PSRAM (allowed: that task never writes flash)
- `operator new` in vision_infer.cpp: C++ allocations made BY the vision
  task prefer PSRAM; every other task keeps normal malloc behaviour
- PSRAM is checked BEFORE loading (model arena ~6 MB + 512 KB reserve),
  because esp-dl aborts on a failed allocation
- After loading, at least 40 KB internal RAM must remain
  (VISION_MIN_INTERNAL_FREE), otherwise the model is unloaded and vision
  stays off
- Frame buffer, model activations, large arrays: PSRAM. Model weights stay
  in flash (not copied). Wi-Fi buffers and DMA descriptors: internal
- Caches stay at default size (see Environment)
- R20 costs ~8 KB static internal RAM (7.4 KB = esp32-camera's jpge
  Huffman tables, .bss) plus the httpd task and sockets on the root (logged
  at start). Moving jpge's .bss to PSRAM needs
  SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY, which also moves lwIP/Wi-Fi/BT
  .bss to PSRAM: not done (networking timing). CAPTURE_HTTP_ENABLED 0
  removes all of it

### Diagnostics

- Serial JSON, one line per second from the lowest-priority task:
  healthy `{"occupancy":N,"ble_count":B,"ble":{...},"inference_ms":T,"vision_age_ms":A,"frames":F,"heap":H}`;
  unhealthy `{"vision":"unhealthy","vision_state":S,"state_ms":M,"vision_detail":"...","ble_count":B,"ble":{...},"heap":H}`;
  `"ble"` = per-class counts {personal, computer, unknown, learned,
  fixture, accessory, tag, total, known_fixtures, learning} (debug only,
  never in reports)
- vision_state: disabled, no_psram, camera_failed, wait_start,
  loading_model, model_failed (detail says why), warming_up, capturing,
  inferring, idle. A state whose state_ms keeps growing is stuck
- Boot: `watchdog: previous run ended: <reason>` (crash, task watchdog,
  no-data watchdog #n, brownout, ...). Before a no-data restart:
  `watchdog: no data sent for N s (limit L s): root= ip= parent= layer= ...`
- R22: `mesh_net: sends to the root failing | last error .. | internal RAM
  free .., largest block .., min .. | pending to parent .. | parent rssi ..`,
  then `still failing: dropping ... rejoining`, `restarting the mesh stack`,
  `sending works again (recovered at stage N)`. The 30 s diag adds
  `largest=` (internal heap) and `reconnects= mesh restarts=`
- `mesh_net: dropped N stale upstream packet(s): <why>`: the link to the
  parent stalled and old data was thrown away (diag line shows
  `upstream pending=` and `flushed=`)
- Log lines: `vision: people=N infer=Tms frame#F ok=1` per picture; memory
  budget at boot, after model load and after the first inference;
  `main: internal RAM after mesh + BLE init`; every 30 s heap/PSRAM free
  and minimum, mesh layer/root/IP/parent RSSI/send counts, task stack
  high-water marks; uplink every 10 s: datagrams sent, send errors, replies
  ok/err/missing, dropped, bad reports

## Known risks

- Internal RAM headroom is small (see Memory rules); every new feature on
  core 0 must report its internal RAM cost
- PSRAM bus contention: inference streams PSRAM on both cores, which can
  slow flash/PSRAM access for Wi-Fi/BLE code even at lowest priority.
  Compare report timing and ble_count with VISION_ENABLED 0 when in doubt
- Inference time on hardware not yet recorded in this spec; must stay
  well under the 9 s period
- YOLO11n COCO was trained on eye-level photos: mount the camera high on a
  wall facing the room, not straight down. Far, small, partly hidden people
  are missed; pictures/posters of people can be counted
- people_count is a snapshot up to ~9 s + inference time old
- Gateway keeps the last people_count of a node whose camera fails (it does
  not fall back to ble_count once people_count was ever sent)
- BLE count is devices, not people: many Android phones do not advertise
  at all, a watch connected to its phone may go quiet, and a rotating
  address can count twice inside the 20 s window
- BLE learning mistakes: an unknown personal device (e.g. an Android phone
  left in the room) heard while the camera sees nobody is learned, and
  later phones with the same advertisement layout are ignored until it is
  forgotten (BLE_LEARN_FORGET_S). A person the camera misses can do the
  same. Rule codes (Apple/Microsoft/appearance) are from public sources
  and may need additions; unknown devices are counted meanwhile
- Wi-Fi/BLE coexistence drops some advertisements; scan duty is configurable
- Root changeover: uplink state is rebuilt on the new root; a root silent
  for >15 s turns every room stale at the gateway
- Gateway IP is fixed until R9 exists; UDP gives no connection error, so
  only missing replies reveal a wrong IP
- More than 32 nodes evicts rooms at the gateway (out of scope)
- Hazard latching: a "SAFE" sent by mistake clears a real alarm (hence
  the R18 rule: SAFE only with fresh readings from every hazard sensor)
- Panic button (R23): while PANIC is sent it hides a FIRE/SMOKE alarm of
  the same room (the gateway holds one hazard per room); FIRE/SMOKE return
  after PANIC_HOLD_S. A loose wire to GND looks like a press. PANIC lasts
  only 20 s at the gateway if the next report says SAFE
- FIRE from a DHT11: it measures air at the node, reads at most ~50 °C and
  reacts slowly; it is a demo trigger, not a fire detector
- Gas thresholds are in placeholder millivolts; a real sensor (e.g. MQ-2)
  needs warm-up time and its own calibration before SMOKE means smoke
- No authentication on gateway ingest
- R20 picture endpoint has no authentication: anyone on the LAN can see
  every room of the mesh (privacy). Pictures can be up to one inference
  time late; a relayed picture also takes the mesh transfer time (~40-60
  chunks, more on deep layers) and briefly shares the mesh with reports
- sdkconfig.defaults vs. a stale generated sdkconfig
- Thermal: inference loads both cores for seconds every 9 s in a small
  enclosure; the period is configurable
- Watchdog resets (R21): an inference longer than 20 s now resets the chip
  (idle tasks starve); a router outage restarts the root with back-off
  (120 s, 240 s, ... 30 min); a restart drops the node's BLE learning (RAM
  only) and the root's uplink batch. Set NODE_WD_ENABLED 0 to rule the
  no-data watchdog out while debugging
- Long-uptime heap fragmentation (watch minimum free heap in the 30 s log)

## Extension points (design for, don't implement)

- New sensor types (pressure, light, battery voltage, ...)
- More hazard rules (flood, gas types): one line in HAZARD_RULES
- Real gas sensor in place of the potentiometer (ppm conversion inside
  sensor_gas.c; heater warm-up before the value counts)
- R9 gateway discovery and R10 offline children (planned, see todo)
- YOLO11n 320 model (~4x faster, sees fewer small people): sdkconfig switch
  + vision_model.h
- Doorway mode with centroid_tracker (needs a fast model and frame rate)
- Per-node room_name / floor / room_id override via NVS
- BLE: merge a rotated address with its predecessor (payload continuity);
  keep learned fixtures across reboots (needs a spec change: RAM only today)
- Send immediately on a large change (hazard changes: done, R24)
- Extra report fields (uptime, seq) as new keys
- Swappable uplink transport (HTTP POST /api/room)
- Optional fixed-root mode; gateway "DISCOVER" request at boot
- Runtime calibration via NVS (confidence, RSSI cutoff, period)
- Re-lock AEC/AWB/AGC on command or schedule

## Code style

- C11, snake_case with component prefix (`ble_scanner_get_count`), light
  comments that explain why
- esp_err_t returns; ESP_ERROR_CHECK only in init, never in runtime paths
- No dynamic allocation in hot paths where a fixed table works; NULL checks
  on every allocation
- Host-testable pure logic stays free of ESP-IDF includes

## Decisions (keep updated; reasons survive here)

- Framework ESP-IDF (esp_mesh required); Arduino-style settings translated
  in sdkconfig.defaults / partitions.csv
- One node = one room; room_id derived by the gateway from "node-XXXXXX";
  room_name = node ID and floor = REPORT_FLOOR as initial values only
- Report format = the gateway room object on both hops (v6, user
  instruction); the root still validates and normalises, so malformed mesh
  data never reaches the gateway
- Transport UDP with batching: counts are overwritten every 3 s, a lost
  datagram heals itself, the gateway recommends UDP for a mesh root
- Camera = YOLO11n whole-room count (user: "YOLO11n fits my use case, the
  camera sees a whole room"), one picture every 9 s; replaces FOMO doorway
  line counting
- 640 model rather than 320: a room view means small people; the 320 model
  stays a switch if time or memory get tight
- people_count = camera only (PEOPLE_COUNT_SOURCE_VISION); the gateway's
  own fallback to ble_count covers camera-less nodes
- Dual-core inference at lowest priority: uses both cores without ever
  delaying mesh or BLE (user: "use both cores fully", "BLE discovery and
  wifi mesh stays fast")
- Auto exposure stays on (room lighting changes over a day)
- Hazards (R18, user request): FIRE from temperature, SMOKE from the gas
  sensor, SAFE otherwise; rules and thresholds in config.h; SAFE only with
  fresh readings, omitted otherwise, so no stale data clears an alarm
- BLE filter (R19): rules + learning combined; ble_count = filtered,
  inclusive (unknown counts); laptops counted, earbuds and tags not
  ("better a false positive than a false negative"); learned fixtures in
  RAM only; learning times configurable with a demo switch
- Gas sensor placeholder: potentiometer on D9, reported as calibrated
  millivolts (gas_mv) so the threshold stays meaningful when a real sensor
  replaces it
- Model embedded in the app (7 MB partition) so one upload flashes code and
  model; packed by tools/pio_espdl_model.py
- First sensor: DHT11 on D10, read via RMT RX (no busy-wait); fake sensor
  off
- Gateway at 192.168.0.102 (fallback until R9 exists)
- Up to 32 nodes (gateway room limit)
- Defaults: report 3 s, BLE TTL 20 s, RSSI -72 dBm, table 256, scan
  50/100 ms, picture period 9 s, min confidence 0.5, warm-up 3 s, batch
  500 ms, child offline timeout 10 s (for R10)

## Stages and process

Done: 1 (mesh), 2 (BLE), 3 (combined report over mesh), 3b (sensor registry),
3c (DHT11), gas sensor + hazards (R18), BLE filter (R19), picture on request (R20), watchdogs (R21), mesh recovery (R22), panic button (R23), immediate hazard reports (R24) (all built, not yet on hardware), 4b (uplink: validation, batching, UDP, replies), vision (YOLO11n,
dual-core, memory fixes; user reports "kind of accurate occupancy").
To do: 4a (gateway_discovery, R9), 4c (offline children R10 and root
changeover check), 5 (diagnostics and hardening).

For every change state: what to flash, which log lines mean success, what
failure looks like, and for gateway work what to see on the gateway
(GET /api/status, dashboard, or the serial log). Test the uplink with the
gateway dashboard and tools/sim_esp_nodes.py running alongside.

## Calibration notes (also in the README)

- Mounting: high on a wall or in a corner, looking across the room
- VISION_MIN_CONFIDENCE (0.5): stand in the far corners, watch
  `vision: people=` (debug logging on vision_infer prints boxes and scores);
  lower it if distant people are missed, raise it if objects are counted
- VISION_CAPTURE_PERIOD_MS (9000): keep well above the logged `infer=`
- BLE_RSSI_MIN_DBM (-72): read a known phone's RSSI at the room edge, set the
  cutoff a few dB below; repeat just outside the room
- BLE filter: watch the serial `"ble"` object. Many `unknown` in an empty
  room = fixtures not yet learned (wait BLE_LEARN_EMPTY_S, or use
  BLE_LEARN_DEMO 1). A phone in `learned` = it was in the room while the
  camera saw nobody
- VISION_LOCK_AUTO_CONTROLS: only for rooms with constant lighting
- Hazard thresholds (HAZARD_*_ON / _OFF): watch `gas_mv` / `temp_c` in the
  reports, set ON where the alarm should start and OFF a little below

## Open questions (ask, don't guess)

1. Does the gateway parse the hex in "node-" IDs case-insensitively? The
   firmware sends uppercase (node-11EE94); the table's example is lowercase
2. Measured inference time and internal RAM after the first inference on
   hardware (record them here under Memory rules)
3. Is floor 1 right for all nodes, or should floor come from NVS per node?
4. Which accuracy problems remain in "kind of accurate" (missed far people,
   false hits, mounting)? That decides between tuning confidence, the 320
   model, or a custom-trained model

## Changing this spec

Edit this file and prompt: "CLAUDE.md changed: see <R-numbers / format
changes>. Compare it to the current code, list what must change, flag
anything that breaks the frozen report format, then implement."

## History (condensed)

- v1: BLE counter + sensors over mesh, TCP to a server
- v2: uplink to the STM32H7 Room Gateway over UDP 5005 with batching;
  discovery (R9), offline children (R10), replies (R11) specified
- v3: gateway 192.168.0.102, node = room, PlatformIO 6.2.0, ESP-IDF pinned
- v4: overhead doorway counter with Edge Impulse FOMO + centroid tracker;
  BLE retuned (-72 dBm, 20 s, 50/100 ms)
- v5: FOMO replaced by YOLO11n whole-room count every 9 s, dual-core at
  lowest priority; DHT11 on D10; memory fixes (boot order, caches back to
  default, CPU 240 MHz, PSRAM-first C++ heap for the vision task)
- v6: one report format = gateway room object on both hops (separate
  mesh/gateway contracts dropped, people_count = camera only, hazard never
  generated, floor added); vision state in serial JSON; camera PSRAM DMA
  and vision stack in PSRAM to free internal RAM. Later: gas sensor on D9
  (potentiometer placeholder) and hazard rules (R18: FIRE, SMOKE, SAFE);
  BLE personal-device filter (R19: rules + camera/stationarity learning);
  picture on request (R20: GET /capture?id=<node-id> on the root, relayed
  over the mesh in chunks, one JPEG, no auth); watchdogs (R21: task watchdog
  resets, no-data restart with back-off, boot reason in the log)
