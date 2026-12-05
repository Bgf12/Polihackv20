# Room Occupancy & Disaster Gateway — STM32H753ZI (NUCLEO-H753ZI)

```
ESP32 room nodes ──ESP-WIFI-MESH──► Wi-Fi router ◄──Ethernet (RMII/LAN8742A)── NUCLEO-H753ZI
                                         ▲
                     phone app ──────────┘   HTTP REST + SSE on :80
```

Bare-metal STM32Cube HAL + LwIP 2.1 (raw API, `NO_SYS=1`), fully polled main loop, no `malloc`.

## Build / flash / monitor

```sh
pio run                 # build
pio run -t upload       # flash via ST-LINK
pio device monitor      # 115200 8N1 on the ST-LINK virtual COM port
```

On boot the UART prints the assigned IP:

```
================================================================
  GATEWAY IP : 192.168.1.37  (dhcp)
  Phone app  : http://192.168.1.37/api/status   (SSE: /api/events)
  Browser    : http://192.168.1.37/   or   http://roomgw.local/
  ESP ingest : UDP 192.168.1.37:5005  or  POST http://192.168.1.37/api/room
================================================================
```

DHCP is tried for 10 s; after that the static fallback `192.168.1.200/24` is used.
Change it in `include/app_config.h`, or override any value from `platformio.ini`
(`build_flags = -DNET_STATIC_IP=10,0,0,50`).

## Endpoints

| Who       | Endpoint                          | Notes |
|-----------|-----------------------------------|-------|
| ESP mesh  | `UDP :5005`                       | JSON datagram; gateway replies `{"ok":true,"accepted":N}` |
| ESP mesh  | `POST /api/room`                  | same JSON in the body |
| Phone app | `GET /api/status` (`/api/rooms`)  | full snapshot, CORS `*` |
| Phone app | `GET /api/events`                 | Server-Sent Events, `event: status` every 1 s and on every change |
| Anyone    | `GET /`                           | built-in live dashboard |
| Anyone    | `GET /api/info`                   | IP, MAC, firmware version, ports, ETH counters, map + flash status |
| Phone app | `GET /api/map`                    | floor-plan SVG (`image/svg+xml`), `ETag` / `If-None-Match` → 304 |
| Phone app | `POST /api/map` (or `PUT`)        | upload a new SVG (raw body, max 48 KB) |
| Phone app | `DELETE /api/map`                 | back to the built-in placeholder plan |
| Phone app | `POST /api/room/location`         | place / move / rename one room (or several) |
| Phone app | `POST /api/rooms/locations`       | batch "Save layout" |
| Phone app | `PUT /api/rooms/{id}/location`    | same, id taken from the URL |
| Admin     | `DELETE /api/room?id=101`         | forget a room (also removes its placement) |
| Discovery | mDNS `roomgw.local`, `_http._tcp` | |
| Discovery | `UDP :5006`                       | 2 s broadcast beacon; send `DISCOVER` to get a unicast reply |

Ingest accepts a single object, an array of objects, or `{"rooms":[...]}`, so the
mesh root can batch its children. Missing fields keep their previous value.
An id (`id`, `room_id` or `node_id`) is required. A report without `online`
counts as `online:true`.

### Telemetry schema v1 (ESP32-S3 nodes)

```json
{"v":1,"id":"node-a1b2c3","ble_count":3,"sensors":{"temp_c":21.4}}
```

| Key | Meaning on the gateway |
|-----|------------------------|
| `v` | schema version; ignored, so later versions with extra keys still parse |
| `id` | node id string, kept as `node_id` and mapped to a numeric `room_id` (below) |
| `ble_count` | stored as `people_count` (BLE devices seen = occupancy estimate) |
| `sensors.temp_c` | stored as `temp_c` (−100 to 200 °C; out-of-range values are ignored); other sensors are ignored |

How `id` becomes `room_id`. The numeric `room_id` is what the map, the API and
flash persistence key on, and it is stable across reboots:

| `id` sent | `room_id` |
|-----------|-----------|
| `"node-"` + 1–7 hex digits, e.g. `"node-a1b2c3"` | the hex value: 10597059 (case-insensitive) |
| a number, or digits in a string (`101`, `"101"`) | that number (legacy nodes) |
| any other string (printable ASCII, max 24 chars) | FNV-1a hash in 0x40000000–0x7FFFFFFF |

A node's room is named after its `node_id` until the app renames it. The new schema
has no `hazard` or `online`. Nodes that detect hazards can still add
`"hazard":"FIRE"` (and `room_name`, `online`) to the same object.

### Legacy format (still accepted)

```json
{"room_id":101,"room_name":"Lab A","people_count":3,"hazard":"NONE","online":true}
```

`hazard` is free text (normalised to upper-case `[A-Z0-9_]`). `"NONE"`, `""`, `null`,
`"OK"`, `"CLEAR"` and `"SAFE"` all mean no hazard.

### Snapshot semantics

* `stale`: no report for `ROOM_STALE_TIMEOUT_MS` (15 s), or the node sent `online:false`.
* `state`: `BLOCKED` if there is a hazard, `SAFE` if no hazard and not stale, `UNKNOWN` if no hazard but stale.
* A stale room **keeps its last known hazard**. An alarm does not clear itself because the node went silent.
* `total_people` counts only rooms that are not stale. `unaccounted_people` is the last known count in stale rooms.
* `building_status`: `EMERGENCY` if any hazard, `DEGRADED` if any room is stale, otherwise `NORMAL`.

## Floor plan and room placement

The gateway stores one floor-plan SVG plus an `(x, y)` position for each room, so
the app can draw the rooms on the plan.

**Coordinates** are in the SVG's own user units (its `viewBox`). For the built-in
plan that is `0 0 800 600`. Values are floats, are returned rounded to 0.01, and
must be within ±100000.

**Upload a map:**

```sh
curl -X POST --data-binary @floor.svg -H 'Content-Type: image/svg+xml' http://192.168.1.37/api/map
# {"status":"ok","ok":true,"bytes_stored":4120,"map_version":"1c2b3a4d","persisted":"pending"}
```

* Send the body with `Content-Length`. Chunked transfer gets `411`.
* The body is streamed straight into RAM as TCP segments arrive, so its size is
  not limited by the 6 KB request buffer.
* `Expect: 100-continue` is answered.
* The body must look like an SVG: an `<svg` root, ending in `>`, with no NUL bytes.
  Otherwise the upload gets `415`.
* Larger than `MAP_SVG_MAX_BYTES` (**48 KB**) gets `413` with `max_bytes`.
* `503` means the previous map is still being sent to someone. Retry after a
  second or two.
* The old map stays in place until a new upload has arrived complete and passed
  the check.

`GET /api/map` serves the SVG with these headers:

* `ETag: "<map_version>"`. Send it back in `If-None-Match` to get `304`.
* `Content-Security-Policy: default-src 'none'` and `nosniff`, because the SVG is
  user content served from the gateway's origin. Show it in an `<img>` or
  `<image>`, or in your native SVG renderer. Do not inject it into a web page
  with `innerHTML`.

**Place rooms:**

```sh
curl -X POST http://192.168.1.37/api/room/location -H 'Content-Type: application/json' \
     -d '{"room_id":101,"room_name":"Lab A","x":245.5,"y":380.0}'
# {"ok":true,"updated":1,"rejected":0,"room":{"room_id":101,...,"x":245.5,"y":380.0,"has_coords":true}}

curl -X POST http://192.168.1.37/api/rooms/locations -H 'Content-Type: application/json' \
     -d '{"rooms":[{"room_id":101,"x":245.5,"y":380.0},{"room_id":102,"x":510.0,"y":380.0}]}'
# {"ok":true,"updated":2,"rejected":0}
```

* Both routes accept one object, an array, or `{"rooms":[...]}`.
* `room_name` is optional. If you send it, the app's name wins over the
  `room_name` in ESP telemetry from then on.
* `"x":null,"y":null` (or `"has_coords":false`) takes a room off the map.
* Invalid entries are skipped and counted in `rejected`, with the last `error`.
* The response is `400` if nothing was applied, or `507` if the room table is full.

How placement interacts with the rest of the room table:

* **ESP telemetry never changes `x`, `y`, `has_coords`, or an app-set name.**
* You can place a room before its node has ever reported. The room then shows
  `reported:false` and is `stale` (`UNKNOWN`) until the first report arrives, and
  until then it counts as a stale room in `building_status`.
* Rooms the app has placed or named are never evicted when the table is full.

`/api/status` and every SSE event now also carry:

* `map_available`, which is always `true`.
* `map_custom`, `map_bytes`, and `map_version` (the CRC32 / ETag). Re-download
  the map when `map_version` changes.
* `layout_saved`, which is `false` while changes are not yet in flash.
* Per room: `x` and `y` (`null` when the room is not placed), `has_coords`, and
  `reported`.

Every room also carries `node_id` (string, `null` for legacy numeric nodes) and
`temp_c` (number, `null` until a node reports a temperature).

The placement routes accept the node's string id too, for example
`{"id":"node-a1b2c3","x":245.5,"y":380.0}`.

### Persistence (internal flash)

The map and the room layout (`room_id`, app-set name, `x`, `y`) are saved to
flash bank 2, sectors 6 and 7 (`0x081C0000`–`0x081FFFFF`). The linker script
stops the firmware at 1792 KB so the firmware can never overlap that area.

* **When it saves:** 2 s after the last change (`PERSIST_DEBOUNCE_MS`), so a burst
  of edits costs only one sector erase.
* **Which sector:** saves alternate between the two sectors. Each image has a
  magic number, a sequence number, and CRC32s on the header, the layout and the
  SVG.
* **Write order:** the payload is programmed and read back first. The 32-byte
  header word is written last, as the commit point. A power cut during a save
  leaves the previous image intact.
* **Non-blocking:** the save never stalls the main loop. The erase runs in the
  background on bank 2 while code runs from bank 1. Programming is 16 flash
  words (256-bit) per loop pass.
* **Boot:** the newest valid image is restored. Reads run with ECC bus faults
  masked, so a corrupted word is detected rather than causing a reset loop.
* **Status:** `GET /api/info` shows the save state, number of saves, errors and
  image sequence number.
* **Turning it off:** build with `-DENABLE_FLASH_PERSIST=0` for RAM-only storage.
  The map and layout are then lost on reset.
* **Wear:** each save erases one 128 KB sector. Flash endurance is about 10k
  cycles per sector, and the two sectors share the load.

### Built-in editor

`http://<ip>/` shows the floor plan with live room markers. You can:

* Drag a marker to move a room, or click a room card and then click the map to
  place it.
* **Save layout** sends all your moves in one `POST /api/rooms/locations`.
* **Upload SVG** sends a file to `POST /api/map`.
* **Default map** reverts to the built-in plan.

## Quick test without ESPs

```sh
python3 tools/sim_esp_nodes.py --discover
python3 tools/sim_esp_nodes.py 192.168.1.37 --fire node-a1b2c3
python3 tools/sim_esp_nodes.py 192.168.1.37 --legacy       # old room_id format
curl -s http://192.168.1.37/api/status | jq
curl -N http://192.168.1.37/api/events
echo '{"v":1,"id":"node-a1b2c3","ble_count":2,"sensors":{"temp_c":21.4}}' | nc -u -w1 192.168.1.37 5005
```

## Layout

| File | Purpose |
|------|---------|
| `src/main.c` | MPU + caches, 400 MHz clock (HSI), LEDs, super-loop |
| `src/net_server.c` | netif, DHCP/static fallback, UDP ingest, discovery, mDNS, HTTP/SSE API |
| `src/ethernetif.c` | HAL ETH ↔ LwIP glue, LAN8742 link handling, DMA buffers |
| `src/room_state.c` | room table, staleness, totals, map placement, `snprintf` JSON serialiser |
| `src/map_store.c` | double-buffered floor-plan SVG store + built-in default plan |
| `src/persist.c` | non-blocking flash save/restore of map + layout (bank 2, sectors 6/7) |
| `src/json_mini.c` | allocation-free JSON reader |
| `src/debug_log.c` | non-blocking ring-buffered UART log (`printf` routed here) |
| `include/app_config.h` | all tunables |
| `include/lwipopts.h` | LwIP configuration |
| `linker/STM32H753ZITX_FLASH_ETH.ld` | adds the D2 SRAM ETH DMA sections |
| `scripts/lwip.py` | compiles LwIP from the STM32CubeH7 package |

## Cortex-M7 cache and DMA coherency

| Address | Contents | MPU attribute |
|---------|----------|---------------|
| `0x30000000` (1 KB) | ETH RX/TX DMA descriptors | Device, shareable, non-cacheable |
| `0x30000400`–`0x30006580` | 12 × 1536 B RX buffers + 4 × 1536 B TX buffers | Normal, non-cacheable (32 KB region) |
| AXI SRAM `0x24000000` | everything else, including the LwIP heap and the 2 × 48 KB SVG buffers | cacheable (write-back) |
| Flash `0x081C0000`–`0x081FFFFF` | saved map + layout (2 × 128 KB sectors) | not used by the firmware image |

RX is zero-copy: DMA buffers are wrapped in `pbuf_custom`. TX copies each frame
into a non-cacheable buffer. This keeps the LwIP heap cacheable, and the DMA
never reads from flash or DTCM. Linker `ASSERT`s fail the build if the buffers
outgrow the MPU regions.

## LEDs

* **LD1 (green):** fast blink while there is no IP, slow blink once online.
* **LD2 (yellow):** flashes on each accepted room update.
* **LD3 (red):** on while any room reports a hazard.
