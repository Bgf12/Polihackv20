# fire_presence_esp

ESP32-S3 (Seeed XIAO ESP32S3 Sense) firmware: BLE device counting, a room
person counter (esp-dl YOLO11n on the camera, one picture every 9 s), and
pluggable sensors (DHT11 temperature/humidity), reported over ESP-WIFI-MESH to
the Room Gateway.

The spec is `CLAUDE.md`. Every tunable lives in
`components/app_config/include/config.h`.

## Build

- PlatformIO Core 6.2.0, `espressif32@6.13.0`, ESP-IDF v5.5.3 (pinned in `platformio.ini`)
- Credentials: copy `components/app_config/include/secrets.example.h` to
  `secrets.h` (git-ignored) and edit it.
- Vision model: YOLO11n (COCO, 640x640, INT8) from the `espressif/coco_detect`
  component, downloaded by the component manager on the first build.
  `tools/pio_espdl_model.py` packs it into the app image (about 2.9 MB), so one
  upload flashes code and model. The model is chosen in `sdkconfig.defaults`
  (`CONFIG_*COCO_DETECT*`) and `components/camera_vision/vision_model.h`.
- After editing `sdkconfig.defaults`, delete `sdkconfig.seeed_xiao_esp32s3`.
- After adding a source file to any component, run `pio run -t clean` once.
- `pio run -t upload && pio device monitor` (the upload writes about 5.5 MB)

## What the numbers mean

Every report, node to root and root to gateway, is the gateway's room object:

    {"v":1,"id":"node-11EE94","people_count":4,"ble_count":9,
     "sensors":{"temp_c":21.4,"hum_pct":40},"floor":1,
     "room_name":"node-11EE94","online":true}

- `ble_count`: personal BLE devices (phones, watches, laptops and devices
  that could not be identified) with RSSI above the cutoff, heard in the
  last 20 s. Room fixtures (TVs, beacons, thermostats, HomeKit/Apple TV),
  earbuds and tags are filtered out:
  - **rules** read each advertisement (Apple, Microsoft, appearance,
    service UUIDs);
  - **learning** catches fixtures the rules miss: everything unidentified
    that is heard while the camera sees an empty room for
    `BLE_LEARN_EMPTY_S` (180 s), and fixed-address devices that stay put
    for `BLE_LEARN_STATIONARY_S` (30 min). Learned fixtures live in RAM and
    are relearned after a reboot.
  - **Demo:** set `BLE_LEARN_DEMO 1` in `config.h`: leave the room for 20 s
    and the room's devices are learned; stationary learning takes 1 min.
  - Switches: `BLE_COUNT_UNKNOWN`, `BLE_COUNT_COMPUTERS`,
    `BLE_COUNT_ACCESSORIES`, `BLE_COUNT_TAGS`.
  - The serial JSON shows the breakdown: `"ble":{"personal":..,"computer":..,
    "unknown":..,"learned":..,"fixture":..,"accessory":..,"tag":..,"total":..,
    "known_fixtures":..,"learning":true/false}`.
  It is still an **estimate**: many Android phones don't advertise at all,
  and a phone that rotates its address can count twice for a few seconds.
- `people_count`: persons YOLO11n found in the latest picture (score at least
  `VISION_MIN_CONFIDENCE`). It is a snapshot, at most 9 s plus inference time
  old. People hidden behind furniture, far away or cut off by the frame
  edge are missed. Left out while the camera is unhealthy. The gateway shows
  `ble_count` instead only for nodes that have never sent `people_count`.
- `floor` (`REPORT_FLOOR`) and `room_name` (the node ID) are only initial
  values; renaming or moving the room in the app or dashboard wins.
- `hazard`: `FIRE` when `temp_c` reaches `HAZARD_FIRE_ON_C` (45), `SMOKE`
  when `gas_mv` reaches `HAZARD_SMOKE_ON_MV` (2000), otherwise `SAFE`. An
  alarm stays on until the value drops below its `..._OFF` threshold. If
  both are active, the first rule in `HAZARD_RULES` wins (FIRE). `SAFE` is
  sent only when every hazard sensor has a fresh reading; if one is missing
  or failing the key is left out, so the gateway keeps its last state. All
  thresholds and rules are in the Hazards block of `config.h`;
  `HAZARD_ENABLED 0` switches the key off.
- Hazard changes go out at once: when a reading raises or clears a hazard
  (or the panic button is pressed, or PANIC ends) the node sends a report
  right away instead of at the next 3 s tick, and the root forwards a
  report carrying an alarm to the gateway without its 500 ms batching
  wait. At most one early report per second (`HAZARD_URGENT_MIN_GAP_MS`);
  `HAZARD_URGENT_ENABLED 0` switches it off. How fast a hazard is noticed
  still depends on the sensor: gas every 200 ms, DHT11 every 2 s.
- Panic button: a push button from D8 to GND (no resistor needed, the
  internal pull-up is used). A press sends `hazard` = `PANIC` at once and
  for the next `PANIC_HOLD_S` (20) seconds, ahead of FIRE/SMOKE; pressing
  again restarts the time. Settings in the panic block of `config.h`
  (`PANIC_ENABLED 0` switches it off).
- Serial JSON: while vision is unhealthy, `vision_state`, `state_ms` and
  `vision_detail` say which stage it is in, for how long, and why it failed.
- `temp_c`, `hum_pct`: DHT11 on pin D10, read every 2 s (left out when the
  sensor is missing or failing).
- `gas_mv`: gas sensor on pin D9, in calibrated millivolts (average of 16
  ADC reads, every 1 s). For now the "gas sensor" is a potentiometer between
  3V3 and GND with its wiper on D9: turn it past ~2/3 to trigger `SMOKE`.
  A real analog gas sensor can replace it (max ~3.1 V on the pin; use a
  divider for 5 V modules).

## How the two cores are used

- Core 0: Wi-Fi/mesh, NimBLE, uplink, reports, sensors, serial telemetry.
- Core 1: the vision task (capture, preprocessing, YOLO11n) and the camera driver.
- During inference, esp-dl splits every convolution between a worker on each
  core. The core-0 worker runs at priority 1, below every networking task, so
  it only gets CPU time that mesh, BLE and reporting leave unused. A busy root
  therefore makes inference slower, never the network.

## Calibration notes

- **Mounting**: YOLO11n was trained on everyday eye-level photos. Mount the
  camera high on a wall or in a corner, looking across the room, not straight
  down.
- **Confidence** (`VISION_MIN_CONFIDENCE`, default 0.5): stand in the far
  corners and watch the `vision: people=` lines (debug logging on
  `vision_infer` also prints each person's box and score). Lower the value if
  distant people are missed, raise it if furniture or pictures are counted.
- **Picture period** (`VISION_CAPTURE_PERIOD_MS`, default 9000): the log shows
  `infer=` per picture. Keep the period well above it.
- **BLE RSSI cutoff** (`BLE_RSSI_MIN_DBM`): stand at the edge of the room
  with a phone, read the RSSI of a known device at the distance you want
  counted, and set the cutoff a few dB below it. Repeat with the phone just
  outside that distance.
- **Lighting**: auto exposure, gain and white balance stay on, because room
  light changes over a day. `VISION_LOCK_AUTO_CONTROLS 1` freezes them after
  the boot warm-up.

## Watchdogs

A node restarts itself when something is stuck:

- a task hangs (report, sensors, uplink) or a core is busy for more than
  20 s: the task watchdog resets the chip;
- it has sent no data for 120 s (`NODE_WD_NO_SEND_S`): a normal node
  counts reports its mesh parent accepted, the root counts datagrams sent
  to the gateway. Repeated restarts wait longer each time (240 s, 480 s,
  ... up to 30 min), so a router outage does not reboot the mesh every
  two minutes.

After every boot the log says why the previous run ended
(`watchdog: previous run ended: ...`). `NODE_WD_ENABLED 0` switches the
no-data restart off for debugging.

## Picture on request

Open `http://<root IP>/capture?id=node-11EE94` in a browser (or
`curl -o room.jpg "http://<root IP>/capture?id=node-11EE94"`) to get one
JPEG from that node's camera as it is now. Without `id` (or with the root's
own ID) you get the root's camera. Only the mesh root has an IP on the
LAN, so always ask the root (its IP is in the router's client list or in
its log); it fetches the picture from the other node over the mesh, in
1 KB pieces, and passes it on. Each request takes exactly one new picture;
there is no video. If an inference is running, the picture is taken right
after it (up to a few seconds), plus the mesh transfer.

Answers: `400` badly formed id, `404` that node is not in the mesh right
now, `503` the node's camera is not available or another picture is in
progress, `504` no complete answer over the mesh in time. There is **no password**:
anyone on the LAN can look into the room. Set `CAPTURE_HTTP_ENABLED 0` in
`config.h` to remove the feature completely (it also frees ~8 KB RAM).

## Privacy

Apart from the picture on request above, no image, crop or embedding is
stored, logged or transmitted. Each frame is returned to the camera driver
right after inference. Only the person count
(in reports) and, at debug log level, box corners and scores leave the vision
component.
