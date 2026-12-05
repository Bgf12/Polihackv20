# Project: ESP32-S3 BLE counter + pluggable sensors over ESP-WIFI-MESH, reporting to the Room Gateway

> v4: adds an overhead-doorway people counter using Edge Impulse FOMO on the
> XIAO ESP32S3 Sense camera (requirements R12-R17, "vision" payload key,
> core split, memory rules). BLE counting is retuned (RSSI filter, 20 s TTL,
> 50 ms / 100 ms scan). Everything else from v2/v3 still applies.
> v3: open questions answered (gateway at 192.168.0.102, each node = one room,
> flat sensor keys, up to 32 nodes, PlatformIO Core 6.2.0 + latest ESP-IDF).
> v2 changes still apply: uplink targets the STM32H7 Room Gateway (see
> Room-Gateway-LAN-API-Guide.md). The mesh-internal payload (contract A) is
> UNCHANGED. See the changelogs at the bottom.

## Goal

Every node scans for BLE advertisers, counts devices currently in range, reads
any attached sensors (e.g. temperature, types may change later), and reports
the results over an ESP-WIFI-MESH network. The mesh root translates the reports
into the gateway's room-object format and sends them to the Room Gateway on
the building LAN.

Each node is also a privacy-preserving overhead doorway people counter: the
OV2640 camera looks straight down at a doorway, an Edge Impulse FOMO model
detects heads/people on-device, a centroid tracker follows them, and crossings
of a virtual line increment entries and exits. No image ever leaves the chip.
BLE density monitoring and camera counting run side by side on the same node.

## Environment

- Build system: PlatformIO, framework = espidf, board = <seeed_xiao_esp32s3>
- PlatformIO Core: 6.2.0
- ESP-IDF: latest available through PlatformIO's espressif32 platform. In
  Stage 1, resolve the exact platform and ESP-IDF versions, pin both in
  platformio.ini, and tell me the versions. Do not guess APIs: where the
  esp_mesh, NimBLE or lwIP API differs between ESP-IDF 5.x releases, say so.
- Board: Seeed Studio XIAO ESP32S3 Sense (8 MB flash, 8 MB octal PSRAM,
  OV2640 on the Sense expansion board, U.FL external antenna)
- Language: C for the firmware; C++ only where the Edge Impulse SDK requires it
  (isolated in the camera_vision component; extern "C" public header)
- Framework stays ESP-IDF (esp_mesh is required). The Arduino-style settings
  map to ESP-IDF as follows, all in sdkconfig.defaults / partitions.csv:
  octal PSRAM (CONFIG_SPIRAM_MODE_OCT, 80 MHz), flash QIO 80 MHz, 8 MB flash
  size, a custom partitions.csv with one large factory app partition of at
  least 3 MB and no OTA slots (the "Huge APP" equivalent), NimBLE host from
  ESP-IDF (NOT NimBLE-Arduino, NOT Bluedroid), NimBLE host task pinned to
  core 0, camera via the espressif/esp32-camera component (idf_component.yml)
- Camera pins (XIAO ESP32S3 Sense, mandatory, in config.h only):
  PWDN -1, RESET -1, XCLK 10, SIOD 40, SIOC 39,
  Y9 48, Y8 11, Y7 12, Y6 14, Y5 16, Y4 18, Y3 17, Y2 15,
  VSYNC 38, HREF 47, PCLK 13. No other component may use these GPIOs.
- Edge Impulse model: FOMO INT8, 96x96 grayscale input, exported as the
  C++ library (ESP-IDF compatible, with ESP-NN optimizations). The model
  header name and project name are placeholders in ONE file
  (vision_model.h) so swapping models touches nothing else.
- Same firmware on every node; no per-board configuration. Nodes without a
  given sensor attached must work unchanged.

## Functional requirements (numbered, so they can be referenced later)

R1. Mesh: ESP-WIFI-MESH (esp_mesh), self-organizing, any node may become root.
    Root connects to router <2.4 GHz, WPA2-PSK>. Mesh ID, channel, max layers,
    max connections and passwords live in config.h.
R2. BLE: NimBLE, observer role only, passive scan, scan window <50 ms> on a
    <100 ms> interval (about 50% duty, both in config.h), duplicates NOT
    filtered so last-seen times refresh. An advertisement counts only if its
    RSSI is above <-72 dBm> (config.h); weaker ones are ignored entirely.
    Count = distinct addresses with a qualifying advertisement within the last
    <20> seconds (rolling TTL, not a cumulative count). This reduces, but does
    not remove, inflation from smartphone address randomization.
    Fixed-size table of <size></size> entries; behavior when full: evict oldest.
    Addresses are kept in RAM only.
R3. Node ID: derived from the factory MAC, format "node-XXXXXX" (last 3 bytes).
R4. Reporting: every <3> seconds each node sends one report toward the root
    (gateway marks a room stale after 15 s of silence; recommended rate is
    2 to 5 s). Add a small random jitter so nodes do not transmit in lockstep.
R5. Uplink (CHANGED): the root forwards reports to the Room Gateway as
    gateway room objects (contract B) over UDP to <gateway-ip></gateway>:5005.
    - Root converts mesh payloads to contract B in the uplink component only.
    - Root batches several rooms into one JSON array per datagram, flushed
      every <UPLINK_BATCH_MS> or when the datagram would exceed
      <1200> bytes (hard limit: stay under 1400, gateway reads max 1472).
    - Uplink starts when a node becomes root and stops cleanly when it stops
      being root (close socket, free buffers).
    - The root's own report goes through the same path as forwarded ones.
    - Gateway fallback IP: 192.168.0.102 (the gateway's address on the
      192.168.0.0/24 network); the router is assumed to be in the same subnet.
    - Transport stays swappable behind the uplink API (HTTP POST /api/room
      is the documented alternative, not built now).
R6. Failed sends (no parent, no route, queue full, UDP sendto error) are
    normal: log at low severity, never crash or block.
R7. Sensors: the firmware supports pluggable sensor sources through one common
    interface (name, init, read -> named values, own sample interval).
    Each sensor is enabled or disabled in config. Initial sensor set:
    none yet.
R8. Reports include the latest value of every enabled, healthy sensor under a
    "sensors" object (contract A). A failed, missing or stale sensor is
    omitted from the report. Never send a fake value (no 0 or -999 as
    "no reading").
R9. (NEW) Gateway address: the root learns the gateway IP from the gateway's
    UDP discovery beacon on port 5006 (match "service":"room-gateway", use
    the "ip" field, not the packet source). If no beacon is heard within
    <GW_DISCOVERY_TIMEOUT_S>, use the fallback IP from config.h
    (default 192.168.0.102). Re-resolve
    if the beacon IP changes or after <N></n> consecutive missing replies.
    No mDNS.
R10. (NEW) Offline children: the root tracks the last report time of each
    child node (fixed table, <=32 entries, matching the gateway room limit).
    When a child is silent for <CHILD_OFFLINE_S> (shorter than the gateway's
    15 s stale timeout is NOT required; default 10 s), the root sends
    {"room_id":<id></id>,"online":false} once, and sends normal reports again
    when the child returns.
R11. (NEW) Gateway replies: the root reads the gateway's JSON reply datagram
    without blocking (non-blocking socket or short timeout on the uplink
    task). Replies are informational: log {"ok":false,...} at low severity,
    count missing replies for diagnostics (see R9), never wait for them.

R12. Vision capture (core 1): esp_camera, OV2640 at 96x96 grayscale (native
    FRAMESIZE_96X96 + PIXFORMAT_GRAYSCALE; if the driver cannot do that, capture
    a larger grayscale frame and crop/downscale to 96x96, and tell me).
    Frame buffers in PSRAM (fb_location PSRAM, double buffering, GRAB_LATEST
    so inference never works on stale frames). After a warm-up of <30> frames,
    lock auto exposure and auto white balance (and auto gain, which also shifts
    brightness) so doorway lighting changes do not create false detections.
R13. Vision inference (core 1): run_classifier on each frame, FOMO bounding
    boxes -> centroids (x, y) in 96x96 pixel coordinates, minimum confidence
    <0.5> in config.h. Frame rate target <5-10 FPS>, throttled with task
    delays (never delay() / busy-wait) to limit heat. Measure and log the
    inference time per frame.
R14. Tracker (pure logic, no hardware, no heap allocation): fixed array of
    <8> tracks, nearest-centroid matching by Euclidean distance with
    <max_match_distance> px, a track is dropped after <max_disappeared>
    missed frames. Register new tracks only for unmatched detections.
R15. Line crossing: a virtual horizontal line at <LINE_Y> px with a
    hysteresis band of <hysteresis></hysteresis> px. When a track's centroid moves from one
    side to the other, count exactly once per track per crossing:
    top-to-bottom = entry, bottom-to-top = exit (direction invertible in
    config.h). Counters: entries, exits (monotonic, uint32) and
    occupancy = max(0, entries - exits). Counters reset at boot.
R16. Shared state: vision publishes {entries, exits, occupancy, fps,
    inference_ms, healthy} through a snapshot API protected by a mutex (or
    atomics); readers on core 0 never block the camera task for more than
    a few microseconds and never hold the lock across slow calls.
R17. Vision health: if the camera or the model fails to init, or no frame
    arrives within <5> s, vision is marked unhealthy and its data is omitted
    from reports (same rule as sensors: no fake zeros). The node keeps
    working (BLE and mesh) without it. A Sense board without a camera, or
    with VISION_ENABLED off, must behave the same way.

## Frozen contracts (do not change without asking)

### Contract A: mesh-internal payload (node -> root), v4: additive change only

One JSON object per message:
  {"v":1,"id":"node-A1B2C3","ble_count":17,
   "vision":{"entries":1234,"exits":1200,"occupancy":34},
   "sensors":{"temp_c":21.4}}

- "vision" is a NEW optional key (v stays 1; receivers ignore unknown keys).
  It is omitted when vision is disabled or unhealthy (R17). All three fields
  are integers. Worst case without sensors is about 110 bytes.
- "id" and "ble_count" are mandatory; "v" and "sensors" are always present
  ("sensors" may be an empty object)
- sensor keys include their unit (temp_c, hum_pct, pressure_hpa, ...)
- keys are never renamed or removed once released; to change one, add a new key
- max payload size: <256> bytes, enforced in one place; if exceeded, drop
  sensor entries first (never ble_count, vision or id) and log it
- the receiver must ignore unknown keys

### Contract B: root -> Room Gateway (NEW, defined by the gateway API)

UDP datagram to <gateway-ip></gateway>:5005, UTF-8 JSON, one room object or an array of
room objects:
  [{"room_id":10597059,"room_name":"node-A1B2C3","people_count":17,
    "online":true,"temp_c":21.4}, ...]
Mapping from contract A (done only in the uplink component):

- room_id      = integer value of the 3 MAC bytes in "id" (0..16777215,
  within the gateway range 0..2147483647). Decided: each
  node is one room, MAC-derived (NVS override is only an
  extension point)
- room_name    = "id" string (<=32 bytes, no quotes, backslashes or control
  characters; escape or reject)
- people_count = per PEOPLE_COUNT_SOURCE in config.h (default AUTO):
  AUTO   = vision occupancy when vision is healthy,
  otherwise ble_count
  VISION = occupancy only; omit people_count if unhealthy
  BLE    = ble_count always
  (gateway clamps to 0..65535)
- ble_devices  = ble_count, always sent as an extra key (ignored by the
  gateway today, useful on the phone later)
- vision_entries, vision_exits = entries, exits when vision is healthy,
  omitted otherwise (flat extra keys, no nesting)
- online       = true for live reports; false only per R10
- hazard       = OMITTED unless a hazard source exists (see Extension
  points). The gateway keeps the previous hazard when the
  field is omitted. Never send "NONE" as a default
  "no reading": "NONE" actively clears an alarm.
- sensors      = flattened to top-level keys with unit suffix (temp_c,
  hum_pct, ...). The gateway ignores unknown keys. Do NOT
  nest them in a "sensors" object (decided: flat).
- sensor keys must never collide with gateway keys (room_id, id, room_name,
  name, people_count, people, hazard, online, rooms), and must not reuse
  ble_devices, vision_entries or vision_exits
  Gateway facts to design around (from the API guide):
- gateway table: 32 rooms; a full table replaces the longest-stale room
- stale after 15 s without any report; "online":false marks stale at once
- a stale room keeps its last hazard; only "hazard":"NONE" clears it
- UDP replies go back to the sender's source port
- the gateway has no authentication; payload is plain text on the LAN

## Non-goals (do NOT build these)

- No BLE address storage or transmission beyond RAM; counts only
- No OTA, no provisioning UI, no encryption beyond mesh/Wi-Fi defaults
- No server or gateway code, no phone app code
- No sensor-specific logic outside its own driver
- No dynamic sensor discovery or plug-and-play detection (compile-time config only)
- No HTTP/SSE client, no mDNS client (UDP only, per R5 and R9)
- No use of DELETE /api/room or any other gateway endpoint except UDP 5005
  ingest and UDP 5006 discovery
- No images, frames, crops or embeddings stored, logged or transmitted: only
  counters leave the vision component. No face recognition, no identification
- No model training or Edge Impulse project setup (I supply the exported
  library); no MQTT or HTTP client beyond the gateway uplink (optional hooks
  are extension points)
- No Arduino framework, no Bluedroid, no NimBLE-Arduino

## Architecture constraints

- Components, each with a .h API and no cross-includes of internals:
  mesh_net, ble_scanner, sensor_registry, sensor drivers (one per sensor),
  telemetry, uplink, gateway_discovery, camera_vision, centroid_tracker,
  and config.h for all tunables
- camera_vision exposes only: init(), start(), get_snapshot(). It owns the
  camera, the Edge Impulse call and the vision_model.h placeholder.
  centroid_tracker has no ESP-IDF, camera or EI includes (host-testable) and
  exposes only: init(), update(centroids, n), get_counts()
- Core split: core 1 = camera capture, inference, tracker (nothing else runs
  there). Core 0 = Wi-Fi/mesh, NimBLE host, sensor task, telemetry, uplink,
  discovery, diagnostics. Pinning is set in one place with the stack sizes
  and priorities
- No blocking delay() and no busy-wait loops in any task: use vTaskDelay,
  queues, notifications and timers. The camera task yields every frame
  (small vTaskDelay) so the idle task and watchdog run and the enclosure
  does not overheat
- Memory safety: on boot check PSRAM is present and initialized (log size
  and free; abort cleanly with a clear log line if missing and vision is
  enabled). Frame buffers and large arrays use heap_caps_malloc with
  MALLOC_CAP_SPIRAM (ps_malloc equivalent) with NULL checks. DMA and Wi-Fi
  buffers stay in internal RAM. State the EI tensor arena and classifier
  memory placement and total PSRAM/internal budgets at Stage 2b
- Serial JSON telemetry: one line per second with {entries, exits, occupancy,
  ble_count, fps, inference_ms, heap}, written from a low-priority logging
  task through a non-blocking path (a full or absent USB-CDC host must never
  stall any task)
- ble_scanner exposes only: init(), start(), get_count()
- sensor interface: name, init(), read() -> named values, sample interval
- sensor_registry exposes only: register(), sample_all(), get_latest()
- telemetry exposes only: build_report(buf, len) -> bytes written. It builds
  the "sensors" object solely from the registry, never from driver headers.
  It knows nothing about the gateway format.
- uplink owns contract B: parse contract A, map, batch, send, read replies.
  It never includes driver headers or registry internals; it flattens sensors
  generically from the parsed JSON.
- gateway_discovery exposes only: init(), get_ip(), notify_failure()
- Adding a sensor must require exactly: one new driver file, one registry
  entry, one config switch, and nothing else (uplink flattening is generic)
- Sensor reads run on their own task and never block the mesh or BLE tasks.
  Each sensor has its own sample interval; reports carry the latest value.
- If sensors share a bus (e.g. I2C), one component owns the bus. Pins live in config.
- Analog sensors use ADC1 only (ADC2 is unusable while Wi-Fi is on)
- All tunables in config.h or Kconfig; no magic numbers in logic
- Tasks, queues and mutexes: document stack sizes and priorities in one place
- Uplink runs on its own task; slow or failed UDP never stalls mesh receive
- Log periodically: vision state (fps, inference_ms, tracks, entries, exits,
  occupancy, healthy), PSRAM free and minimum free, free heap, minimum free heap, stack high-water marks, mesh
  state (layer, root or not, parent RSSI, send failures), per-sensor health,
  gateway state (resolved IP and source: beacon or fallback, last reply ok,
  missing replies, datagrams sent, children tracked and offline)

## Known risks to design around

- Wi-Fi/BLE radio coexistence: scan duty cycle must be configurable
- Root changes at runtime (socket, discovery state and child table must be
  rebuilt on a new root; the previous root's state is dropped)
- sdkconfig.defaults vs. stale generated sdkconfig
- esp_mesh_post_toDS_state() must be called when the root has an IP
- Long-uptime heap fragmentation
- Slow or failing sensors must not stall reporting
- Payload growth as sensors are added (per-room size inside the 1200-byte
  datagram budget; gateway reads max 1472 bytes)
- Gateway IP changes (DHCP) or fallback 192.168.1.200 on a different subnet
  than the router: UDP gives no connection error, so rely on replies (R11)
- Gateway room table limit of 32: more than 32 nodes will evict rooms
- Hazard latching: sending "NONE" by mistake clears a real alarm; omit
  hazard unless it is known
- BLE count is addresses seen, not people: random/rotating addresses
  inflate it. The gateway will display it as people_count; label it as an
  estimate in docs
- A mesh root that is silent for >15 s turns every room stale at the gateway
  (building_status DEGRADED); root changeover must resume reporting quickly
- No authentication on gateway ingest: anyone on the LAN can inject reports
- Memory and CPU pressure: camera DMA, PSRAM traffic, FOMO inference, Wi-Fi
  mesh and BLE scan on one chip. Budget internal RAM first (mesh root plus
  NimBLE plus camera), expect Wi-Fi/BLE coexistence to drop some adverts
- Thermal throttling in a small enclosure: configurable FPS, task yields
- Lighting changes: AEC/AWB/AGC lock; a re-lock command is an extension point
- Occupancy drift: entries minus exits accumulates counting errors, resets
  to 0 at boot, and a reboot mid-day loses the real count
- Overhead FOMO accuracy depends entirely on the training data (camera
  height, lighting, hats, groups walking side by side); state the model's
  assumptions in the log at boot
- One doorway per node, one node per room: a room with two doorways shows
  up as two rooms on the gateway
- Camera pins are fixed to the board; no other component may claim them

## Extension points (design for, don't implement)

- New sensor types (humidity, pressure, light, battery voltage, ...)
- Hazard sources (smoke, gas, flood): a sensor value of string type mapped to
  the gateway "hazard" field, repeated every report while active, cleared with
  an explicit "NONE" only when the sensor is healthy and reads clear. Added
  to contract A as a new optional key, not a rename.
- Per-sensor sample intervals and calibration offsets in config or NVS
- Send immediately on large change or hazard change, not only on the interval
- Additional payload fields (versioned), e.g. uptime, seq, RSSI histogram
- Swappable uplink transport (HTTP POST /api/room instead of UDP)
- Per-node room_id and room_name override via NVS
- Optional fixed-root mode
- Optional use of the gateway "DISCOVER" request at boot
- Persist occupancy across reboots (NVS with wear limits), manual reset
- Two cameras or two lines per doorway (direction confidence)
- Runtime calibration of line Y, match distance, RSSI cutoff (NVS)
- MQTT or HTTP hooks for the serial JSON telemetry
- Re-lock AEC/AWB/AGC on command or on a schedule

## Code style

- <naming, comment density, error-handling style, e.g. esp_err_t returns with
  ESP_ERROR_CHECK only in init, never in runtime paths>

## Decisions (keep updated; reasons survive here)

- ble_count stays a top-level field in contract A to preserve the original
  contract
- Contract A stays unchanged inside the mesh; translation to the gateway
  format happens only in the root's uplink component, so a gateway change
  touches one component
- Transport to server: UDP (was TCP). Counts are overwritten by the next
  report every 3 s; the gateway recommends UDP for a mesh root forwarding
  many children; hazards are repeated each report so a lost datagram heals
- Sensors flattened to top-level keys in contract B (the gateway ignores
  unknown keys; a nested "sensors" object could be parsed as an extra object
  without room_id)
- hazard omitted by default (see Known risks)
- Each node is one room; room_id = MAC-derived integer, room_name = node ID.
  NVS override stays an extension point
- people_count source: AUTO (v4). Healthy vision occupancy wins, ble_count is
  the fallback for nodes without a working camera. ble_count is an estimate
  of addresses seen, not exact people, and is always sent separately as
  ble_devices
- Vision is a new optional top-level key "vision" in contract A, not a
  sensor-registry entry, because the counters are cumulative integers with
  their own task, core and health rules
- Vision counts are line-crossing counts (entries, exits, occupancy), no images
- Framework stays ESP-IDF; Arduino-oriented settings are translated, see
  Environment
- Sensor values go to the gateway as flat top-level keys (decided)
- Gateway at 192.168.0.102 is both the expected address and the config.h
  fallback; the beacon on UDP 5006 still takes priority if it reports a
  different IP
- Up to 32 nodes (gateway room limit); more than that is out of scope
- No sensor in this phase: ship with an empty sensor registry; the fake sensor
  in Stage 3b only proves the mechanism and is removed or disabled by a
  config switch afterwards
- Stage 3c first sensor: DHT11 on XIAO D10 (GPIO9), keys temp_c and hum_pct,
  2 s interval, read via RMT RX (no busy-wait, interrupts stay on). The fake
  sensor is disabled (it also reports temp_c). GPIO9 is the Sense SD-slot MOSI:
  the SD slot stays unused
- Defaults accepted unless I say otherwise: report interval 3 s, BLE TTL
  20 s, RSSI cutoff -72 dBm, device table 256 entries, scan 50 ms window on
  100 ms interval, vision 8 FPS, 8 tracks, min confidence 0.5, 30-frame
  warm-up, batch window 500 ms, child offline timeout 10 s, code style
  esp_err_t returns with ESP_ERROR_CHECK only in init, snake_case with
  component prefix, light comments

## Deliverables and process

1. First, restate the requirements in your own words, list your assumptions,
   and ask about anything under "Open questions". Do not write code yet.
2. Then deliver in stages, stopping after each one for me to test:
   Stage 1:  platformio.ini, sdkconfig.defaults, CMake layout, bare mesh + hello message
   Stage 2:  BLE scanner with serial output (RSSI cutoff, TTL, 50/100 ms scan)
   Stage 2b: camera + Edge Impulse inference only, serial output of centroids,
   fps, inference_ms and PSRAM/heap budget (no mesh, no tracker)
   Stage 2c: centroid tracker + line counting + serial JSON telemetry, with
   core pinning, mutex snapshot and AEC/AWB/AGC lock; includes the
   calibration notes below
   Stage 3:  combined, with the telemetry payload over the mesh
   Stage 3b: sensor_registry with one fake sensor (constant value), proving the
   payload and the "add a sensor = add one file" rule
   Stage 3c: first real sensor driver (DEFERRED: skip until I name a sensor;
   go from Stage 3b straight to Stage 4a)
   Stage 4a: gateway_discovery on the root (beacon on UDP 5006, fallback IP)
   Stage 4b: uplink to the gateway: mapping, batching, UDP send, replies
   (test with the gateway's dashboard and tools/sim_esp_nodes.py
   running alongside)
   Stage 4c: offline children (R10) and root changeover behavior
   Stage 5:  diagnostics and hardening
3. For every stage state: what to flash, which log lines mean success, and
   what failure looks like. For stage 4 also state what to see on the
   gateway (GET /api/status, the dashboard, or the serial log).

## Calibration notes (to be written into the project README at Stage 2c)

- Line Y: mount the node overhead, run Stage 2b, walk through the doorway,
  note the centroid Y range of a person crossing, set LINE_Y mid-range and the
  hysteresis to about the typical centroid jitter
- Max match distance: about the farthest a head moves between frames at your
  FPS (walking speed in px per frame) plus margin; too small splits tracks
  (double counts), too large merges people (misses)
- BLE RSSI cutoff: stand at the doorway edge with a phone, read the logged
  RSSI of a known device at the distance you want counted, set the cutoff a
  few dB below it; repeat with the phone just outside that distance

## Open questions (ask me, don't guess)

1. PEOPLE_COUNT_SOURCE default: AUTO as written (vision occupancy, BLE
   fallback)? Or VISION only so the gateway never shows a BLE guess as people?
2. Which Edge Impulse export will you give me (C++ library for ESP-IDF), and
   what are the exact project name and model header? (Placeholder for now.)
3. Is every node a Sense board with a downward camera, or only some? (The
   firmware handles both; this only decides the testing plan.)
4. Is one doorway per room correct for your deployment?

- Still open from v3: router SSID, password and channel (placeholders and a
  git-ignored header are fine for Stage 1); first sensor model, bus, pins
  (Stage 3c, deferred)

## Changing this spec later

Edit this file and prompt: "SPEC.md changed: see <R-numbers and contract
changes></r>. Compare it to the current code, list what must change, flag anything
that breaks the frozen contracts, then implement."

## Changelog v1 -> v2

- R4: interval from <N></n> to <3> s (gateway stale timeout is 15 s)
- R5: TCP newline framing to <IP></ip>:<port></port> replaced by UDP room objects to
  <gateway-ip></gateway>:5005 with batching; contract B added; contract A unchanged
- R9, R10, R11 added (discovery, offline children, reply handling)
- New component: gateway_discovery
- Non-goals: no HTTP/SSE/mDNS client, no other gateway endpoints
- Stage 4 split into 4a, 4b, 4c
- Open questions replaced with gateway-specific ones
- Contracts check: contract A is not broken. The server contract changed
  (from TCP newline JSON to gateway UDP room objects), which you requested.

## Changelog v2 -> v3

- Environment: PlatformIO Core 6.2.0; ESP-IDF = latest via PlatformIO, to be
  resolved, pinned and reported in Stage 1
- Gateway fallback IP set to 192.168.0.102; subnet 192.168.0.0/24 assumed
- Decisions: node = room with MAC-derived room_id, ble_count -> people_count,
  flat sensor keys, up to 32 nodes, default tunables accepted
- Stage 3c deferred (no first sensor yet)
- Open questions reduced to credentials and the deferred sensor
- Contracts check: contract A and contract B unchanged

## Changelog v3 -> v4

- Goal and environment: doorway people counter with FOMO on the Sense camera,
  camera pins, ESP-IDF equivalents of the Arduino build settings
- R2 retuned: RSSI cutoff, 20 s TTL, 50/100 ms scan
- R12-R17 added (capture, inference, tracker, line crossing, shared state,
  vision health)
- Contract A: new optional "vision" key (additive, v stays 1). Contract B:
  people_count source selectable, new flat keys ble_devices, vision_entries,
  vision_exits
- New components camera_vision and centroid_tracker; core split; PSRAM, mutex,
  no-delay and non-blocking serial rules; privacy non-goals
- Stages 2b and 2c added; calibration notes added
- Contracts check: no existing key was renamed or removed, so contract A is
  not broken. The meaning of people_count at the gateway changes from BLE to
  vision when a camera is healthy (your request)
