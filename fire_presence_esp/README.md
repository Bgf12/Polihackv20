# fire_presence_esp

ESP32-S3 (Seeed XIAO ESP32S3 Sense) firmware: BLE device counting, an overhead
doorway people counter (Edge Impulse FOMO + centroid tracker), and pluggable
sensors, reported over ESP-WIFI-MESH to the Room Gateway.

The spec is `../claude.md`. Every tunable lives in
`components/app_config/include/config.h`.

## Build

- PlatformIO Core 6.2.0, `espressif32@6.13.0`, ESP-IDF v5.5.3 (pinned in `platformio.ini`)
- Credentials: copy `components/app_config/include/secrets.example.h` to
  `secrets.h` (git-ignored) and edit it.
- Edge Impulse model: the SDK and model live in `components/camera_vision/ei_model/`
  (`edge-impulse-sdk/`, `model-parameters/`, `tflite-model/`, taken from the
  `src/` folder of an Arduino or C++ library export). They are compiled by
  `components/camera_vision/ei_lib/`. The model's name and assumptions are in
  `components/camera_vision/vision_model.h`. The input size comes from the
  model: the 96x96 camera frame is downscaled to it, and centroids are scaled
  back to 96x96 coordinates. Without `ei_model/`, vision reports unhealthy.
- Current model: Edge Impulse project 241127 "esp32-cam-object-detection",
  FOMO int8, 48x48 grayscale, label "Human". It was trained on an ESP32-CAM
  view of whole people, **not** on overhead views of heads, so retrain it on
  overhead doorway images for real counting. ESP-NN is off because this export
  has no ESP32-S3 assembly kernels.
- After editing `sdkconfig.defaults`, delete `sdkconfig.seeed_xiao_esp32s3`.
- `pio run -t upload && pio device monitor`
- Tracker host test: `gcc -std=c11 -Wall -Wextra -I components/centroid_tracker/include
  components/centroid_tracker/centroid_tracker.c test/host/test_tracker.c -o
  test/host/test_tracker && test/host/test_tracker`

## What the numbers mean

- `ble_count` / `ble_devices`: distinct BLE addresses with RSSI above the
  cutoff seen in the last 20 s. This is an **estimate**: phones rotate their
  addresses, so one phone can count more than once.
- `entries` / `exits`: line crossings counted since boot. `occupancy` =
  max(0, entries - exits). Errors add up over the day, and a reboot resets the
  count to 0.
- `people_count` at the gateway is `PEOPLE_COUNT_SOURCE` (default AUTO: vision
  occupancy when the camera is healthy, otherwise `ble_count`).

## Calibration notes

- **Line Y** (`LINE_Y_PX`, `LINE_HYSTERESIS_PX`): mount the node overhead, run
  it, and walk through the doorway while watching the `vision: centroids:`
  log lines. Note the centroid Y range of a person crossing, set `LINE_Y_PX`
  to the middle of that range, and set the hysteresis to about the typical
  centroid jitter.
- **Max match distance** (`TRACKER_MAX_MATCH_DIST_PX`): about the farthest a
  head moves between frames at your FPS (walking speed in px per frame), plus
  a margin. Too small splits tracks (double counts). Too large merges people
  (misses).
- **BLE RSSI cutoff** (`BLE_RSSI_MIN_DBM`): stand at the edge of the doorway
  with a phone, read the RSSI of a known device at the distance you want
  counted, and set the cutoff a few dB below it. Repeat with the phone just
  outside that distance.
- **Direction**: if entries and exits come out swapped, set
  `LINE_INVERT_DIRECTION 1`.
- **Lighting**: AEC/AGC/AWB are locked after 30 warm-up frames. Boot the node
  under normal doorway lighting.

## Privacy

No image, crop or embedding is stored, logged or transmitted. Frames are
returned to the driver right after inference; only centroid coordinates (in
logs) and counters (in reports) leave the vision component.
