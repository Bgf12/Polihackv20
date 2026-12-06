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

The gateway uses the **static IP `192.168.0.102/24`** (gateway `192.168.0.1`), with no DHCP.
Set `NET_USE_DHCP` to 1 to use DHCP instead, with that address as the fallback after 10 s.
Change it in `include/app_config.h`, or override any value from `platformio.ini`
(`build_flags = -DNET_STATIC_IP=10,0,0,50`).

## Endpoints

| Who       | Endpoint                          | Notes |
|-----------|-----------------------------------|-------|
| ESP mesh  | `UDP :5005`                       | JSON datagram; gateway replies `{"ok":true,"accepted":N}` |
| ESP mesh  | `POST /api/room`                  | same JSON in the body |
| Phone app | `GET /api/status` (`/api/rooms`)  | full snapshot, CORS `*`; `?floor=N` lists only that floor's rooms |
| Phone app | `GET /api/events`                 | Server-Sent Events, `event: status` every 1 s and on every change; `?floor=N` as above |
| Anyone    | `GET /`                           | built-in live dashboard |
| Anyone    | `GET /api/info`                   | IP, MAC, firmware version, ports, ETH counters, map + flash status |
| Anyone    | `GET /api/rooms/{id}`             | one node's properties: room object, internal flags, last raw packet as received (`id` = `room_id` or node id) |
| Anyone    | `GET /api/log?since=<seq>&limit=<n>` | event log (RAM only, last 200): hazards, nodes appearing / going silent, layout, floors, maps, network, flash errors; `DELETE /api/log?confirm=yes` clears it |
| Phone app | `GET /api/floors`                 | floors with name, map size, node count, people, status |
| Phone app | `GET /api/floors/{N}`             | one floor |
| Phone app | `POST /api/floors/{N}` (or `PUT`) | add a floor / rename it: `{"floor_name":"First Floor"}` |
| Phone app | `DELETE /api/floors/{N}`          | remove an empty floor (`409` while nodes are on it) |
| Phone app | `GET /api/map?floor=N`            | floor-plan SVG of floor N (`/api/floors/{N}/map` too); no `floor` = floor 0 |
| Phone app | `POST /api/map?floor=N[&name=…]`  | upload floor N's SVG (raw body, max 24 KB; `PUT` and `/api/floors/{N}/map` too) |
| Phone app | `DELETE /api/map?floor=N`         | floor N back to its placeholder plan |
| Phone app | `POST /api/room/location`         | place / move / rename one room (or several) |
| Phone app | `POST /api/rooms/locations`       | batch "Save layout" |
| Phone app | `PUT /api/rooms/{id}/location`    | same, id taken from the URL |
| Admin     | `DELETE /api/room?id=…`, `DELETE /api/rooms/{id}` | forget a room (also its floor, placement and name); `id` = `room_id` or node id, e.g. `node-11EA54` |
| Admin     | `DELETE /api/rooms?confirm=yes[&keep_layout=1]` | **flush all nodes**: `{"ok":true,"removed":N,"kept":M}`. With `keep_layout=1`, rooms the app placed/named/assigned a floor keep their name, floor and position, and only their live data (people, hazard, sensors, last packet) is cleared. Without `confirm=yes` it returns `400`. Floors and maps are not touched. |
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
| `people_count` | people counted by the node's camera: **the reference for `people_count` in the API** |
| `ble_count` | BLE devices seen; used as `people_count` only for nodes that have never sent `people_count` (no camera). Once a node has sent `people_count`, its `ble_count` no longer changes the count |
| `sensors.temp_c` | stored as `temp_c` (−100 to 200 °C; out-of-range values are ignored) |
| `sensors.hum_pct` | stored as `hum_pct`, relative humidity 0–100 % (out-of-range values are ignored); other sensors are ignored |
| `floor` (optional) | initial floor number; used only until the app assigns the node a floor |
| `ip` (optional) | the node's own IPv4 address: the camera snapshot `http://<ip>/capture?id=<node_id>` then goes straight to the node instead of to the mesh root |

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
* `building_status` (and each floor's `floor_status`): `CRITICAL_<HAZARD>` if any
  room has a hazard (`CRITICAL_FIRE`, `CRITICAL_GAS`, …; FIRE wins, otherwise the
  longest-running hazard), `DEGRADED` if any room is stale, otherwise `NORMAL`.
  `emergency` is `true` whenever there is a hazard, and `alert_floors` lists the
  floor numbers that have one (for a "FIRE ON FLOOR 1" banner).
  *Changed in 1.1: this was `EMERGENCY`.*
* `max_temp_c`: hottest last-known temperature (stale nodes included), `null` if none.

## Floors, floor plans and room placement

The gateway keeps up to `MAX_FLOORS` (**6**) floors. Each floor has a number
(`0` = ground, `1`, `2`, …, `-1` = basement; −10 to 99 allowed), a name
(max 23 bytes) and its own floor-plan SVG. Every room has a `floor` plus an
`(x, y)` position on that floor's plan.

* Floor 0, "Ground Floor", exists from the start. Other floors are created when
  you upload a map for them, name them with `POST /api/floors/{N}`, or place a
  node on them. Default names: "Floor 2", "Basement 1".
* A floor without an uploaded map serves a placeholder: the built-in plan on
  floor 0, and a generated plan showing the floor number and name elsewhere.
* A 7th floor gets `507` (map upload, placement and `POST /api/floors/{N}`).
* `DELETE /api/floors/{N}` only works on a floor with no nodes on it, and the last
  floor cannot be deleted (`409`).

```sh
curl http://192.168.1.37/api/floors
# {"max_floors":6,"floor_count":2,"default_floor":0,"map_max_bytes":24576,"floor_min":-10,"floor_max":99,
#  "floors":[{"floor":0,"floor_name":"Ground Floor","map_bytes":4120,"has_custom_map":true,
#             "map_version":"1c2b3a4d","node_count":3,"placed_nodes":3,"floor_people":7,
#             "unaccounted_people":0,"active_alerts":0,"stale_rooms":0,"max_temp_c":22.1,
#             "floor_status":"NORMAL"}, ...]}

curl -X POST http://192.168.1.37/api/floors/1 -d '{"floor_name":"First Floor"}'
# {"ok":true,"floor":1,"floor_info":{"floor":1,"floor_name":"First Floor",...}}
```

**Upload a map:**

```sh
curl -X POST --data-binary @first.svg -H 'Content-Type: image/svg+xml' \
     'http://192.168.1.37/api/map?floor=1&name=First+Floor'
# {"status":"ok","ok":true,"floor":1,"bytes_stored":3890,"map_version":"1c2b3a4d",
#  "persisted":"pending","floor_info":{"floor":1,"floor_name":"First Floor",...}}
```

* Without `floor` the upload goes to floor 0 (the old single-map behaviour).
  `name` (URL-encoded, optional) names the floor in the same request.
* Send the body with `Content-Length`. Chunked transfer gets `411`.
* The body is streamed straight into RAM as TCP segments arrive, so its size is
  not limited by the 6 KB request buffer.
* `Expect: 100-continue` is answered.
* The body must look like an SVG: an `<svg` root, ending in `>`, with no NUL bytes.
  Otherwise the upload gets `415`.
* Larger than `MAP_FLOOR_SVG_MAX_BYTES` (**24 KB** per floor) gets `413` with
  `max_bytes`. A floor number out of range gets `400`.
* `503` means old maps are still being sent to someone or saved to flash.
  Retry after a second or two.
* The old map stays in place until a new upload has arrived complete and passed
  the check.

`GET /api/map?floor=N` serves the SVG with these headers (`404` for an unknown floor):

* `ETag: "<map_version>"`. Send it back in `If-None-Match` to get `304`.
* `X-Floor: N`.
* `Content-Security-Policy: default-src 'none'` and `nosniff`, because the SVG is
  user content served from the gateway's origin. Show it in an `<img>` or
  `<image>`, or in your native SVG renderer. Do not inject it into a web page
  with `innerHTML`.

**Place rooms:**

```sh
curl -X POST http://192.168.1.37/api/room/location -H 'Content-Type: application/json' \
     -d '{"id":"node-a1b2c3","floor":1,"room_name":"Server Room","x":310.5,"y":195.0}'
# {"ok":true,"updated":1,"rejected":0,"room":{"id":"node-a1b2c3",...,"floor":1,...,"x":310.5,"y":195.0,"has_coords":true}}

curl -X POST http://192.168.1.37/api/rooms/locations -H 'Content-Type: application/json' \
     -d '{"rooms":[{"id":"node-a1b2c3","floor":0,"x":245.5,"y":380.0},{"id":"node-d4e5f6","floor":1,"x":310.5,"y":195.0}]}'
# {"ok":true,"updated":2,"rejected":0}
```

* Both routes accept one object, an array, or `{"rooms":[...]}`.
* `floor` is an integer. **If it is omitted, the room stays on its current floor**
  (floor 0 for a new room), so an x/y-only update never moves a node to another
  floor. A floor that does not exist yet is created (if a slot is free).
* `room_name` is optional. If you send it, the app's name wins over the
  `room_name` in ESP telemetry from then on.
* `"x":null,"y":null` (or `"has_coords":false`) takes a room off the map.
* Invalid entries are skipped and counted in `rejected`, with the last `error`.
* The response is `400` if nothing was applied, or `507` if the room table or
  the floor slots are full.

How placement interacts with the rest of the room table:

* **ESP telemetry never changes `x`, `y`, `has_coords`, an app-set name, or a
  floor the app assigned.** A node may send `"floor":N` with its telemetry: it is
  used until the app places the node or sets its floor, then ignored.
* You can place a room before its node has ever reported. The room then shows
  `reported:false` and is `stale` (`UNKNOWN`) until the first report arrives, and
  until then it counts as a stale room in `building_status`.
* Rooms the app has placed or named are never evicted when the table is full.

`/api/status` and every SSE event now also carry:

* `floors`: one summary per floor (same objects as `GET /api/floors`). Re-download
  a floor's map when its `map_version` changes.
* `floor_filter`: the `?floor=` value, or `null`. The filter only limits `rooms`;
  the totals, `building_status`, `alert_floors` and `floors` always cover the
  whole building.
* `map_available` (always `true`), `map_floor`, `map_custom`, `map_bytes` and
  `map_version`: the floor in `?floor=`, or floor 0 without a filter (what plain
  `GET /api/map` serves). `max_floors`.
* `layout_saved`, which is `false` while changes are not yet in flash.
* Per room: `floor`, `x` and `y` (`null` when the room is not placed),
  `has_coords`, and `reported`.

Every room also carries `id` (the node's string id, or the `room_id` as a string
for legacy nodes), `node_id` (string, `null` for legacy numeric nodes),
`ble_count` (same value as `people_count`), `temp_c` (number, `null` until a node
reports a temperature), `has_temp`, `hum_pct` (relative humidity in %, `null` until
reported), `has_hum`, and `ble_devices` (the raw `ble_count` the node last sent,
`null` if it never sent one; unlike `ble_count`, it is not replaced by the camera count). Rooms are sorted by floor, then `room_id`.

The placement routes accept the node's string id too, for example
`{"id":"node-a1b2c3","x":245.5,"y":380.0}`.

### Persistence (internal flash)

The floors (number, name, SVG) and the room layout (`room_id`, node id, floor,
app-set name, `x`, `y`) are saved to flash bank 2, sectors 4–7
(`0x08180000`–`0x081FFFFF`), as two alternating 256 KB images (sectors 4–5 and
6–7). The linker script stops the firmware at 1536 KB so it can never overlap
that area. All 6 floors at the full 24 KB fit in one image.

* **When it saves:** 2 s after the last change (`PERSIST_DEBOUNCE_MS`), so a burst
  of edits costs only one save.
* **Which image:** saves alternate between the two images. Each has a magic
  number (`RGW2`), a sequence number, and CRC32s on the header, the floor table,
  the layout and every SVG.
* **Write order:** the payload is programmed and read back first. The 32-byte
  header word is written last, as the commit point. A power cut during a save
  leaves the previous image intact.
* **Non-blocking:** the save never stalls the main loop. The erases run in the
  background on bank 2 while code runs from bank 1. Programming is 16 flash
  words (256-bit) per loop pass.
* **Boot:** the newest valid image is restored. Reads run with ECC bus faults
  masked, so a corrupted word is detected rather than causing a reset loop.
* **Upgrading from 1.0:** a single-map image from firmware 1.0 (sectors 6/7,
  `RGW1`) is migrated once at boot: its map becomes floor 0's map and every
  placed room goes on floor 0. It is then saved in the new format. A 1.0 map
  over 24 KB cannot be migrated; the room placements still are.
* **Status:** `GET /api/info` shows the save state, number of saves, errors and
  image sequence number.
* **Turning it off:** build with `-DENABLE_FLASH_PERSIST=0` for RAM-only storage.
  Floors, maps and layout are then lost on reset.
* **Wear:** each save erases two 128 KB sectors. Flash endurance is about 10k
  cycles per sector, and the two images share the load.

**RAM:** the SVGs live in a pool of `MAX_FLOORS + 1` buffers of 24 KB (168 KB of
AXI SRAM). The spare buffer receives uploads, so a failed upload never touches
the current map.

### Built-in editor

`http://<ip>/` shows one tab per floor (people count, red when the floor has
an alert), a "FIRE ON FIRST FLOOR" style banner, and the selected floor's plan
with live room markers. You can:

* Drag a marker to move a room, or click a room card and then click the map to
  place it. This also moves the room to the floor being shown.
* **✎** on a room card renames the room (`POST /api/room/location` with `room_name`). The new name is saved to flash and later names in ESP telemetry are ignored.
* **📷** on a room card (or **Camera** in Properties) shows a snapshot from the node's camera.
  The browser loads `http://<node-ip>/capture?id=<node_id>` (e.g. `/capture?id=node-11EA54`)
  directly from the node, so the device viewing the
  dashboard must be able to reach the nodes on the LAN. **Capture** takes a new picture,
  **auto 2 s** refreshes it continuously, and **open** shows the full image in a new tab.
  The `id` tells the ESP that receives the request which node's camera to answer with. With
  ESP-WIFI-MESH the request goes to the mesh root (the IP the packets come from), which must
  answer for or forward to that node. A node that sends its own `"ip"` in telemetry is asked
  directly. Legacy numeric nodes get `id=<room_id>`. `GET /api/rooms/{id}` shows the address used
  (`internal.capture_url`).
* **ⓘ** on a room card opens **Properties**: everything the gateway knows about that node as JSON (`GET /api/rooms/{id}`), including the last packet exactly as the node sent it (up to `ROOM_RAW_MAX` = 320 bytes). It refreshes every 2 s while open; **Copy** puts the JSON on the clipboard. **Delete node** removes the room (a node that is still sending comes back as a new room).
* **Save layout** sends all your moves in one `POST /api/rooms/locations`.
* **Upload SVG** sends a file to `POST /api/map?floor=N` for the floor shown.
* **Placeholder map** reverts that floor to its placeholder plan.
* **+ Floor**, **Rename floor**, **Delete floor** manage the floors.
* **▦ All floors** (optional, off by default) switches to an overview. Every floor plan is scaled
  down into one grid, highest floor at the top. Each floor shows its people, status, max
  temperature and live markers with rescue ranks, and a floor with an alert is outlined in red.
  Clicking a floor (or a floor tab) opens it in the normal editor. Editing is off in the overview,
  and the browser remembers the choice.

**Connection slots:** the gateway serves `HTTP_MAX_CONNS` (6) TCP connections at once, and a
browser keeps several idle keep-alive connections open. When all slots are taken, a new client
closes the connection that has been idle the longest (logged as `[http] all 6 connections in
use: closing idle one ...`) instead of being reset. A client is only refused (TCP reset, logged)
if every slot is busy sending.

### Emergency priority panel (firefighters)

While any room reports a hazard, the dashboard opens an **Emergency priority** panel on the right
(on top on phones). It is computed in the browser from `/api/status`, so the API is unchanged.

* **Incidents:** one box per hazard type: floors, the room where it **started** (the hazard that
  has been active longest), how many sensors report it, and the max temperature.
* **Rescue order:** every **occupied room ranks above every empty room** (lives first). Within the
  occupied rooms the score is **people × danger²**, so a few people in the fire come before many
  people far away from it. Danger is the highest value over all hazard rooms of:

  | Position relative to a hazard | Danger |
  |---|---|
  | in the hazard room | 1.0 (origin 1.3) |
  | same floor, both on the map | 0.35 – 0.8, closer is higher |
  | same floor, not on the map | 0.5 |
  | 1 / 2 floors **above** (smoke rises) | 0.45 / 0.3 |
  | 1 floor below | 0.2 |
  | elsewhere in the building | 0.1 |

  This is multiplied by the incident size (+15 % per extra sensor reporting the same hazard,
  max ×2). Then +0.3 for a room at ≥ 50 °C (+0.1 at ≥ 35 °C), and +0.15 when its sensor went
  silent (the people count is then the last known value, marked `~`).
* **Then the hazard rooms without people** follow ("EXTINGUISH" for the origin, "CHECK" for the
  rest).
* **The hazard type decides how danger spreads**, and nothing is assumed to be a fire:

  | Hazard names (contains) | Icon | Danger to other rooms |
  |---|---|---|
  | `FIRE`, `FLAME`, `BURN` | 🔥 | same floor by distance, floors **above** more (smoke rises); empty origin = "EXTINGUISH" |
  | `SMOKE` | 💨 | like fire |
  | `GAS`, `CO`, `CO2`, `LPG`, `TOXIC`, `CHEM` … | ☣️ | same floor only |
  | `FLOOD`, `WATER`, `LEAK` | 🌊 | same floor, floors **below** more (water flows down) |
  | `PANIC`, `SOS`, `HELP`, `MEDICAL`, `DURESS`, `BUTTON` | 🆘 | **none**: only that room, counted as at least 1 person even if the camera sees nobody |
  | `INTRUDER`, `THREAT`, `SECURITY` … | 🚨 | same floor only |
  | anything else | ⚠️ | same floor only |

  Rooms that no hazard affects are not listed. The building status still says which hazard is
  active (`CRITICAL_PANIC`, `CRITICAL_FIRE` …); FIRE is reported first only if a node actually
  reports FIRE.
* **Using it:** each entry says why it is ranked there. Clicking it switches to that floor and
  flashes the marker. Ranks (`#1`, `#2` …) are also drawn next to the markers on the map.

The ranking is an aid. It only knows what the sensors report: rooms without a node and people
the camera or BLE count missed are not in it.

### Event log

The gateway keeps the **last 200 events** in a RAM ring buffer (`EVENT_LOG_SIZE`, about 20 KB
of D2 SRAM). When it is full, the oldest event is overwritten. Nothing goes to flash, so the log
is empty after a restart.

It logs events only, never telemetry:

| Severity | Events |
|---|---|
| alert | hazard raised or changed (`PANIC in "Lab" (First Floor), 2 people`); a room with an active hazard went silent |
| warn | node went silent or reported offline; room deleted / all nodes flushed; floor deleted; table full (silent room evicted); Ethernet link lost; flash save failed |
| info | hazard cleared; new node appeared; node back online / first report; room renamed, moved to another floor or taken off the map; room placements saved (with the client IP); floor added / renamed; floor plan uploaded / removed; gateway online (IP); gateway started; layout restored from flash |

`GET /api/log?since=<seq>` returns the events after sequence number `seq`, oldest first (up to
`limit`, default 100; `"more":true` means ask again). Each event has `seq`, `ago_ms`, `t_ms` (since
boot), `severity`, `type`, `room_id`, `floor` and `text`. The gateway has no clock, so convert
`ago_ms` to the phone's time. `oldest_seq` greater than `since + 1` means events were overwritten
before you fetched them. Every status update carries `log_seq` (the newest sequence number), so
clients only fetch when it changes. A smaller `log_seq` than last time means the gateway
restarted.

The dashboard shows it in the **Event log** panel below the room cards. Newest first, with
your local time; filter All / Warnings + alerts / Alerts only; click a room event to jump to
it on the map; **Clear** empties it.

## Debug button (blue user button B1)

Open the ST-LINK serial port (`pio device monitor`, 115200 8N1), then:

* **Short press:** ingest debug ON/OFF. While ON, the yellow LED stays lit (it blinks off on each
  update) and every packet from the ESPs (UDP :5005 and `POST /api/room`) is printed, first raw and
  then as the gateway decoded it:

  ```
  [dbg] 51234 ms UDP from 192.168.1.50:4210, 74 bytes: {"v":1,"id":"node-a1b2c3","people_count":4,"ble_count":9,...}
  [dbg]   parsed id=node-a1b2c3 room_id=10597059 people_count=4 ble_count=9 temp_c=21.40 floor=- hazard=- name=- -> OK
  [dbg]   room now: "Lab" floor 2 people 4 (camera) hazard NONE
  [dbg]   => accepted 1 object(s)
  ```

  Rejected objects show the reason (`missing room_id`, `invalid id`, `malformed JSON` …), and values
  the gateway ignored because the app set them (floor, name) are marked. Packets longer than
  `DEBUG_DUMP_MAX_BYTES` (600) are cut in the printout only.
* **Long press (1.5 s):** prints the whole room table: node id, room, name, floor, people (camera or
  BLE), temperature, hazard, state, last seen and the sender's IP.

Debug mode is off after every reset.

## Quick test without ESPs

```sh
python3 tools/sim_esp_nodes.py --discover
python3 tools/sim_esp_nodes.py 192.168.1.37 --fire node-a1b2c3
python3 tools/sim_esp_nodes.py 192.168.1.37 --hazard node-a1b2c4=PANIC   # panic button
python3 tools/sim_esp_nodes.py 192.168.1.37 --legacy       # old room_id format
python3 tools/sim_esp_nodes.py 192.168.1.37 --floors       # nodes announce floors 0, 0, 1, -1
curl -s http://192.168.1.37/api/status | jq
curl -s 'http://192.168.1.37/api/status?floor=1' | jq '.rooms'
curl -s http://192.168.1.37/api/floors | jq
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
| D2 SRAM `0x30008000` (183 KB) | 7 × 24 KB floor-plan SVG buffers, room table | cacheable (default map), CPU only |
| DTCM `0x20000000` (101 KB) | LwIP heap + pools, debug log ring, HTTP response scratch | not cached (TCM), CPU only |
| AXI SRAM `0x24000000` (168 KB static) | HTTP connection buffers, everything else; the rest is stack | cacheable (write-back) |
| Flash `0x08180000`–`0x081FFFFF` | saved floors, maps + layout (2 × 256 KB images) | not used by the firmware image |

RX is zero-copy: DMA buffers are wrapped in `pbuf_custom`. TX copies each frame
into a non-cacheable buffer. This keeps the LwIP heap cacheable, and the DMA
never reads from flash or DTCM. Linker `ASSERT`s fail the build if the buffers
outgrow the MPU regions.

**RAM use** (after moving CPU-only buffers out of AXI SRAM): AXI 172 KB of 512 KB,
DTCM 101 KB of 128 KB, D2 212 KB of 288 KB. Buffers tagged `.d2_bss` / `.dtcm_bss`
are `NOLOAD` sections cleared in `main()`. Never pass them to a DMA.

`GET /api/info` → `"mem"` reports the high-water marks. Read them after real use
before shrinking anything:

* `ram`: static use per bank, and how much AXI SRAM is left for the stack.
* `stack.peak`: deepest stack use. The free stack is painted with a pattern at boot.
* `lwip.heap` / `lwip.pools`: size, in use, `peak`, `errors` (a non-zero `errors`
  means that pool or heap ran out).
* `http`: connection peak, evictions and refusals, and the TX/RX buffer and
  `/api/status` size peaks.
* `log_dropped`: debug-log characters lost because the UART could not keep up.

## Idle sleep (low power)

At the end of every main-loop pass the Cortex-M7 enters **core Sleep** with
`__DSB(); __ISB(); __WFI();`. `SLEEPDEEP` is cleared at boot, so this is never
Stop mode. Clocks, the PLL, Ethernet DMA, RMII and the UART all keep running,
and no clock setting is changed.

* **Wake sources:** SysTick (every 1 ms, which also drives LwIP timers and
  every polled task) and the Ethernet RX interrupt.
* **The Ethernet RX interrupt only wakes the core.** Frames are still read in
  the main loop, so a request is handled as soon as it arrives.
* **No missed wake-ups:** the check for unread frames and `__WFI()` run with
  interrupts masked, so a frame that arrives in between still wakes the core.
* **Longest added delay:** 1 ms, for polled work such as flash saves and UART
  output. The 16-byte UART FIFO lasts about 1.4 ms at 115200 baud, so it is
  refilled in time.

## LEDs

* **LD1 (green):** fast blink while there is no IP, slow blink once online.
* **LD2 (yellow):** flashes on each accepted room update.
* **LD3 (red):** on while any room reports a hazard.
