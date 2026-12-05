# fire_presence_esp

ESP32-S3 (Seeed XIAO ESP32S3 Sense) firmware: BLE device counting, a room
person counter (esp-dl YOLO11n on the camera, one picture every 9 s), and
pluggable sensors (DHT11 temperature/humidity), reported over ESP-WIFI-MESH to
the Room Gateway.

The spec is `../claude.md`. Every tunable lives in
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
- After adding a new file to `components/sensor_drivers/`, run `pio run -t clean` once.
- `pio run -t upload && pio device monitor` (the upload writes about 5.5 MB)

## What the numbers mean

Every report, node to root and root to gateway, is the gateway's room object:

    {"v":1,"id":"node-11EE94","people_count":4,"ble_count":9,
     "sensors":{"temp_c":21.4,"hum_pct":40},"floor":1,
     "room_name":"node-11EE94","online":true}

- `ble_count`: distinct BLE addresses with RSSI above the cutoff seen in the
  last 20 s. This is an **estimate**: phones rotate their addresses, so one
  phone can count more than once.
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

## Privacy

No image, crop or embedding is stored, logged or transmitted. Each frame is
returned to the camera driver right after inference. Only the person count
(in reports) and, at debug log level, box corners and scores leave the vision
component.
