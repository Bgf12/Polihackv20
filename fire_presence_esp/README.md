# fire_presence_esp

ESP32-S3 (Seeed XIAO ESP32S3 Sense) firmware: BLE device counting, an overhead
camera people count (people visible in the current frame), and pluggable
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
- Vision backend: chosen in `components/camera_vision/vision_model.h`
  (`VISION_BACKEND`). Either way, vision reports one number: people
  detected in the current frame.
  - `VISION_BACKEND_ESPDL` (current): ESP-DL `pedestrian_detect`
    (PicoDet int8, 224x224 RGB) from the local `esp-dl/` clone, through
    `components/camera_vision/idf_component.yml`. The camera captures
    240x240 RGB565. About 125 ms per inference on the S3, so expect ~5-7 FPS.
    It is trained on side and oblique views of whole pedestrians, not on
    overhead heads.
    - PlatformIO does not run ESP-DL's CMake custom steps, so
      `tools/espdl_pregen.py` (an `extra_scripts` pre-build hook) packs the
      model, generates its `.S` embed file, and links `libfbs_model.a`.
    - ESP-DL's configure step needs PyYAML in PlatformIO's ESP-IDF Python:
      `~/.platformio/penv/.espidf-5.5.3/Scripts/python -m pip install pyyaml`
  - `VISION_BACKEND_EI`: Edge Impulse project 241127 (FOMO int8, 48x48
    grayscale, "Human"), in `ei_model/`, built by `ei_lib/`. ESP-NN is off
    because this export has no S3 assembly kernels. It is also not trained on
    overhead views.
- After editing `sdkconfig.defaults`, delete `sdkconfig.seeed_xiao_esp32s3`.
- `pio run -t upload && pio device monitor`

## What the numbers mean

- `ble_count` / `ble_devices`: distinct BLE addresses with RSSI above the
  cutoff seen in the last 20 s. This is an **estimate**: phones rotate their
  addresses, so one phone can count more than once.
- `people` (vision): number of people the model detects in the current camera
  frame. It is not a count of people who passed through.
- `people_count` at the gateway is `PEOPLE_COUNT_SOURCE` (default AUTO: vision
  `people` when the camera is healthy, otherwise `ble_count`).

## Calibration notes

- **BLE RSSI cutoff** (`BLE_RSSI_MIN_DBM`): stand at the edge of the doorway
  with a phone, read the RSSI of a known device at the distance you want
  counted, and set the cutoff a few dB below it. Repeat with the phone just
  outside that distance.
- **Lighting**: AEC/AGC/AWB are locked after 30 warm-up frames. Boot the node
  under normal doorway lighting.

## Privacy

No image, crop or embedding is stored, logged or transmitted. Frames are
returned to the driver right after inference; only centroid coordinates (in
logs) and counters (in reports) leave the vision component.
