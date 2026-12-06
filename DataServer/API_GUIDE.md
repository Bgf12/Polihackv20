# Room Gateway LAN API Guide

Dec 5, 2026 · @BGF

## Overview

The STM32H7 gateway sits on the building LAN by Ethernet. ESP32 room nodes push occupancy and hazard reports to it, and the phone app reads the aggregated building state from it. Everything is plain HTTP and UDP on the local network: no cloud, no authentication.

&#91;embedded content: system overview · 3 parts on one LAN\]

Nodes push to the gateway; the phone pulls from it. Physically every hop passes through the router.

| Client | Talks to | Protocol |
| --- | --- | --- |
| ESP-WIFI-MESH nodes (root or any node) | `UDP <gateway-ip>:5005` or `POST http://<gateway-ip>/api/room` | JSON |
| Phone app | `GET http://<gateway-ip>/api/status` and `GET /api/events` | HTTP/1.1 JSON, Server-Sent Events |
| Browser (testing) | `http://<gateway-ip>/` | built-in dashboard |

### Finding the gateway

The gateway gets its address from the router by DHCP. If no DHCP answer arrives within 10 s it uses the fallback `192.168.1.200/24`. Use any of these to find it:

1. **Serial log:** the ST-LINK virtual COM port (115200 8N1) prints a `GATEWAY IP` banner whenever the address changes.
2. **mDNS:** `http://roomgw.local/`. The gateway also advertises an `_http._tcp` service named "Room Gateway" with TXT records `path=/api/status` and `type=room-gateway`.
3. **UDP discovery:** listen for the broadcast beacon on UDP port 5006 (every 2 s), or send the text `DISCOVER` to port 5006 and read the unicast reply. See Other endpoints for the beacon format.
4. **Router admin page:** the DHCP client list shows the hostname `roomgw`.

Android does not resolve `.local` names in every app; use UDP discovery there. For a demo, a DHCP reservation on the router keeps the IP fixed.

### CORS and content types

Every HTTP response carries `Access-Control-Allow-Origin: *`, and `OPTIONS` preflight requests get a `204` reply allowing `GET, POST, PUT, DELETE, OPTIONS` and the `Content-Type` and `If-None-Match` headers. Web views and browser-based apps can call the API directly. Request bodies are JSON, except the SVG body of `POST /api/map`; the `Content-Type` header is not checked. All JSON is UTF-8.

## Sending room data (ESP nodes)

Nodes report by sending a JSON room object over UDP to port 5005 or by `POST /api/room`. Both run the same parser, produce the same reply and update the same table. UDP is the lighter choice for a mesh root forwarding many children. HTTP suits nodes that need a guaranteed, ordered delivery.

### Room object

ESP32-S3 nodes send telemetry schema v1. Only `id` is required; any field left out keeps its previous value:

```json
{"v":1,"id":"node-11EA54","people_count":1,"ble_count":114,"sensors":{"temp_c":26.9,"hum_pct":33},"floor":1,"room_name":"node-11EA54","online":true}
```

| Field | Alias | Type | Required | Rules |
| --- | --- | --- | --- | --- |
| `id` | `room_id`, `node_id` | string or integer | yes | Identifies the room; see the id mapping below |
| `v` |  | integer | no | Schema version. Ignored, so later versions with extra keys still parse. |
| `people_count` | `people` | integer | no | People counted by the node's camera. This is the reference for `people_count` in the API. Clamped to 0 to 65535. |
| `ble_count` |  | integer | no | BLE devices seen. Shown in the API as `ble_devices`. Used as the people count only for nodes that have never sent `people_count` (no camera). Clamped to 0 to 65535. |
| `sensors.temp_c` | `temp_c` (top level) | number | no | °C, −100 to 200; out-of-range values are ignored. |
| `sensors.hum_pct` | `hum_pct` (top level) | number | no | Relative humidity, 0 to 100 %; out-of-range values are ignored. Other keys in `sensors` are ignored. |
| `room_name` | `name` | string | no | A new room is named after its node id (or `Room <id>` for a numeric id). Ignored once the app has named the room. Cut to 32 bytes (UTF-8 safe); control characters become spaces. |
| `hazard` |  | string or `null` | no | Upper-cased, kept to `A-Z 0-9 _`; spaces and `-` become `_`; max 15 characters. Not part of schema v1: nodes that detect hazards add it to the same object. |
| `online` |  | boolean | no | `false` marks the room stale at once. Omitted means `true`. |
| `floor` |  | integer | no | Initial floor number, −10 to 99. Used only until the app places the node or sets its floor; a new floor is created if a slot is free. |
| `ip` |  | string | no | The node's own IPv4 address, e.g. `"192.168.1.57"`. Used for its camera snapshot instead of the packet's sender address; needed when a mesh root forwards the packet. Invalid values are ignored. |

### How id maps to room\_id

The gateway keeps a string id as `node_id` and derives a numeric `room_id` from it. The map, the API and the flash layout all key on `room_id`. The same node always gets the same `room_id`, including after a reboot.

| `id` sent | `room_id` |
| --- | --- |
| `"node-"` + 1 to 7 hex digits, e.g. `"node-a1b2c3"` | The hex value: 10597059. Case-insensitive. |
| A number, or digits in a string (`101`, `"101"`) | That number, 0 to 2147483647. This is the old firmware format. |
| Any other string, up to 24 printable ASCII characters | FNV-1a hash in 0x40000000 to 0x7FFFFFFF |

An id with spaces, quotes, backslashes or control characters, or longer than 24 characters, is rejected with `invalid id`.

Nodes on the old firmware keep working unchanged:

```json
{"room_id":101,"room_name":"Lab A","people_count":3,"hazard":"NONE","online":true}
```

Unknown keys are ignored, so nodes can send extra fields (battery, RSSI) without breaking anything.

### Partial updates

A field left out keeps its previous value. A node can send `{"v":1,"id":"node-a1b2c3","ble_count":4}` and the temperature, name and hazard stay as they were. Every accepted report refreshes the room's last-seen time, so a minimal heartbeat is just `{"id":"node-a1b2c3"}`.

### Hazard values

`hazard` is free text so new sensor types need no firmware change. `NONE`, an empty string, `null`, `false`, `OK`, `CLEAR`, `SAFE` and `NORMAL` all mean no hazard. Anything else, for example `FIRE`, `SMOKE`, `COLLAPSE`, `GAS` or `FLOOD`, raises an alert and marks the room `BLOCKED`. To clear an alert, send `"hazard":"NONE"`; silence does not clear it.

### Batching

One message can carry several rooms. Each of these shapes is accepted:

```json
{"room_id": 101, "people_count": 3}
[{"room_id": 101, "people_count": 3}, {"room_id": 102, "hazard": "FIRE"}]
{"rooms": [{"room_id": 101, "people_count": 3}, {"room_id": 102, "hazard": "FIRE"}]}
```

The gateway applies every flat object it finds, so wrappers like `{"rooms":[...]}` work with any key name. Objects nested deeper than 8 levels are rejected. Keep a UDP datagram under about 1400 bytes, roughly 12 to 15 rooms, so it is never fragmented; the gateway reads at most 1599 bytes per datagram.

### Replies

UDP senders get a JSON datagram back to their source port. HTTP senders get it as the response body.

| Outcome | HTTP status | Body |
| --- | --- | --- |
| At least one room applied | `200` | `{"ok":true,"accepted":2}` |
| Nothing applied | `400` | `{"ok":false,"error":"missing room_id"}` |

Error strings: `malformed JSON`, `malformed object`, `no JSON object found`, `missing room_id`, `room table full`. A batch with some bad objects still returns `ok:true`; `accepted` tells you how many landed. The reply is informational: a node does not need to wait for it.

### Room table limits

The gateway tracks up to 32 rooms. When the table is full, a new room replaces the stale room that has been silent longest, but never a room with an active hazard and never a room placed or named from the app. If no room can be replaced, the report fails with `room table full`.

## Reading building state (phone app)

`GET /api/status` returns the whole building in one JSON object: totals first, then one summary per floor, then every known room sorted by `floor`, then `room_id`. `GET /api/rooms` is an alias. `HEAD` works on both. Responses carry `Cache-Control: no-store`. A full 32-room, 6-floor snapshot is at most about 17 KB. Add `?floor=N` (also on `/api/events`) to list only the rooms on floor N; the totals and floor summaries still cover the whole building. An unknown floor gets `404`.

```json
{
  "map_available": true,
  "map_floor": 0,
  "map_custom": true,
  "map_bytes": 4120,
  "map_version": "1c2b3a4d",
  "max_floors": 6,
  "layout_saved": true,
  "gateway_uptime_ms": 84200,
  "total_people": 11,
  "max_temp_c": 64.2,
  "building_status": "CRITICAL_FIRE",
  "emergency": true,
  "alert_floors": [1],
  "active_alerts": 1,
  "unaccounted_people": 0,
  "room_count": 2,
  "safe_rooms": 1,
  "blocked_rooms": 1,
  "stale_rooms": 0,
  "stale_timeout_ms": 15000,
  "floor_filter": null,
  "floors": [
    {"floor": 0, "floor_name": "Ground Floor", "map_bytes": 4120, "has_custom_map": true,
     "map_version": "1c2b3a4d", "node_count": 1, "placed_nodes": 1, "floor_people": 7,
     "unaccounted_people": 0, "active_alerts": 0, "stale_rooms": 0, "max_temp_c": 22.1,
     "floor_status": "NORMAL"},
    {"floor": 1, "floor_name": "First Floor", "map_bytes": 3890, "has_custom_map": true,
     "map_version": "5e6f7a8b", "node_count": 1, "placed_nodes": 1, "floor_people": 4,
     "unaccounted_people": 0, "active_alerts": 1, "stale_rooms": 0, "max_temp_c": 64.2,
     "floor_status": "CRITICAL_FIRE"}
  ],
  "rooms": [
    {"id": "node-a1b2c3", "room_id": 10597059, "node_id": "node-a1b2c3", "room_name": "Lobby",
     "floor": 0, "ble_count": 7, "temp_c": 22.1, "has_temp": true, "hum_pct": 41.0, "has_hum": true,
     "ble_devices": 23, "people_count": 7,
     "hazard": "NONE", "stale": false, "online": true, "state": "SAFE",
     "last_seen_ago_ms": 210, "hazard_for_ms": 0, "updates": 57,
     "reported": true, "x": 245.5, "y": 380.0, "has_coords": true},
    {"id": "node-d4e5f6", "room_id": 13952502, "node_id": "node-d4e5f6", "room_name": "Server Room",
     "floor": 1, "ble_count": 4, "temp_c": 64.2, "has_temp": true, "hum_pct": null, "has_hum": false,
     "ble_devices": 11, "people_count": 4,
     "hazard": "FIRE", "stale": false, "online": true, "state": "BLOCKED",
     "last_seen_ago_ms": 140, "hazard_for_ms": 9300, "updates": 41,
     "reported": true, "x": 310.5, "y": 195.0, "has_coords": true}
  ]
}
```

### Building fields

| Field | Type | Meaning |
| --- | --- | --- |
| `building_status` | string | `CRITICAL_<HAZARD>` if any room has a hazard (`CRITICAL_FIRE`, `CRITICAL_GAS`, …; FIRE wins, otherwise the longest-running hazard), else `DEGRADED` if any room is stale, else `NORMAL`. Firmware 1.0 sent `EMERGENCY` instead of `CRITICAL_…`. |
| `emergency` | boolean | true while any room has a hazard |
| `alert_floors` | array | Floor numbers with an active hazard, ascending, e.g. `[1]` for a "FIRE ON FLOOR 1" banner |
| `max_temp_c` | number or null | Hottest last-known `temp_c` in the building (stale nodes included); null if no node reports a temperature |
| `total_people` | integer | Sum of `people_count` over rooms that are not stale |
| `unaccounted_people` | integer | Sum of last-known `people_count` over stale rooms |
| `active_alerts` | integer | Rooms whose `hazard` is not `NONE`, stale or not |
| `room_count` | integer | Rooms in the table |
| `safe_rooms` | integer | Rooms in state `SAFE` |
| `blocked_rooms` | integer | Rooms in state `BLOCKED` (equals `active_alerts`) |
| `stale_rooms` | integer | Rooms with `stale: true` |
| `stale_timeout_ms` | integer | Silence after which a room turns stale (`ROOM_STALE_TIMEOUT_MS`, 60000 in this build) |
| `gateway_uptime_ms` | integer | Time since the gateway booted; a drop means it rebooted |
| `floor_filter` | integer or null | The `?floor=` value of the request, or null |
| `floors` | array | One summary per floor, ascending floor number (see Floors below) |
| `rooms` | array | Room objects sorted by `floor`, then `room_id`; only floor N with `?floor=N` |
| `map_floor` | integer | Floor the `map_*` fields below describe: the `?floor=` value, or floor 0 (the floor plain `GET /api/map` serves) |
| `max_floors` | integer | Floor slots in this firmware (6) |
| `log_seq` | integer | Sequence number of the newest event log entry; fetch `/api/log` when it changes (see Event log) |
| `map_available` | boolean | Always true: GET /api/map always returns a plan |
| `map_custom` | boolean | true if a plan was uploaded, false for the built-in placeholder |
| `map_bytes` | integer | Size of the current SVG |
| `map_version` | string | CRC32 of the SVG, 8 hex digits, also its ETag; re-download the plan when it changes |
| `layout_saved` | boolean | false while a map or placement change is not yet saved to flash |

### Room fields

| Field | Type | Meaning |
| --- | --- | --- |
| `id` | string | The node's string id; for old-firmware nodes the `room_id` as a string, e.g. `"102"`. Both forms are accepted by the placement endpoints. |
| `room_id` | integer | Numeric room key: the node's numeric id, or derived from its string id (see Sending room data) |
| `floor` | integer | Floor the room is on (0 = ground, −1 = basement); 0 by default |
| `has_temp` | boolean | true once the node has reported a temperature |
| `node_id` | string or null | The node's string id, e.g. node-a1b2c3; null for old-firmware nodes that send a numeric room\_id |
| `temp_c` | number or null | Last reported temperature in °C, 2 decimals; null until the node reports one |
| `hum_pct` | number or null | Last reported relative humidity in %, 2 decimals; null until the node reports one |
| `has_hum` | boolean | true once the node has reported humidity |
| `people_count` | integer | People in the room: the camera count, or the BLE count for nodes that have never sent `people_count`. Kept while stale. |
| `ble_count` | integer | Same value as `people_count` (kept for compatibility; use `ble_devices` for the BLE number) |
| `ble_devices` | integer or null | BLE devices the node last reported (its raw `ble_count`); null if it never sent one |
| `room_name` | string | Display name, up to 32 bytes of UTF-8. Render it as text, never as HTML. A name set from the app overrides the node's. |
| `hazard` | string | `NONE` or an upper-case hazard such as `FIRE` |
| `state` | string | `SAFE`, `BLOCKED` or `UNKNOWN` (see below) |
| `stale` | boolean | No report for `stale_timeout_ms`, or the node sent `online: false` |
| `online` | boolean | The `online` value from the latest report |
| `last_seen_ago_ms` | integer | Time since the latest report |
| `hazard_for_ms` | integer | How long the current hazard has been active; `0` when there is none |
| `updates` | integer | Reports received for this room since boot |
| `reported` | boolean | false for a room placed from the app whose node has not reported yet |
| `x`, `y` | number or null | Position on the floor plan in SVG viewBox units, 2 decimals; null when the room is not placed |
| `has_coords` | boolean | true once the app has placed the room on the map |

### Room state rules

| `hazard` | `stale` | `state` | Suggested UI |
| --- | --- | --- | --- |
| not `NONE` | any | `BLOCKED` | Red; route people away |
| `NONE` | `false` | `SAFE` | Green |
| `NONE` | `true` | `UNKNOWN` | Grey; show "no data" and the last-seen age |

A stale room keeps its last hazard. If a node reporting `FIRE` goes silent, the room stays `BLOCKED` until a node sends `"hazard":"NONE"` or the room is deleted. This is deliberate: a sensor that burned down must not clear its own alarm.

The gateway has no clock, so it sends ages rather than timestamps. To show "last seen at 14:02", subtract `last_seen_ago_ms` from the phone's time when the response arrived.

## Live updates (Server-Sent Events)

`GET /api/events` keeps the connection open and pushes a full snapshot every second, and within about 150 ms of any change. An alarm from a node therefore reaches the phone in well under a second, without polling.

The stream is standard [Server-Sent Events](https://html.spec.whatwg.org/multipage/server-sent-events.html) (`Content-Type: text/event-stream`). It opens with a `retry: 3000` line, then sends events like this:

```
event: status
data: {"gateway_uptime_ms":45200,"total_people":5,"building_status":"NORMAL",...,"rooms":[...]}

```

Each `data` line is one complete `/api/status` object on a single line, so the same parser handles both endpoints. The event name is always `status`; listen for it by name (`addEventListener('status', ...)`), not with `onmessage`.

### What triggers a push

- Any accepted room report, even one that changes nothing.
- A room turning stale or coming back.
- A room being deleted.
- The 1-second timer, so ages and uptime stay fresh.

Pushes from changes are at least 150 ms apart. If the phone reads too slowly to keep up, the gateway skips frames for it rather than queueing them; the next frame is always the current state.

### Connections and reconnecting

- At most 4 event streams at a time. A fifth gets `503` with `{"ok":false,"error":"too many event streams"}`.
- The gateway sends TCP keepalives and drops a phone that stops answering after about 16 s.
- If the stream breaks (Wi-Fi roam, gateway reboot), reconnect after a short delay. Browser `EventSource` does this by itself using the `retry` value. Native clients should do the same.
- Keep a fallback: if no event arrives for about 3 s, poll `GET /api/status` once a second until the stream is back. The built-in dashboard works this way.

## Other endpoints

| Method and path | Purpose |
| --- | --- |
| `GET /` (`/index.html`) | Built-in live dashboard for checking the system from any browser |
| `GET /api/info` | Gateway identity, address, Ethernet counters, map details and flash save state |
| `GET /api/floors` | All floors with name, map size and version, node count, people and status |
| `GET /api/floors/<N>` | One floor; `404` if unknown |
| `POST /api/floors/<N>` or `PUT` | Create floor N or rename it: `{"floor_name":"First Floor"}` |
| `DELETE /api/floors/<N>` | Remove an empty floor and its plan |
| `GET /api/map?floor=<N>` | Floor-plan SVG of floor N, also `/api/floors/<N>/map`; without `floor`, floor 0 |
| `POST /api/map?floor=<N>` or `PUT` | Upload floor N's plan, up to 24 KB |
| `DELETE /api/map?floor=<N>` | Floor N back to its placeholder plan |
| `POST /api/room/location` | Place, move or rename one room |
| `POST /api/rooms/locations` | Save the positions of many rooms in one request |
| `PUT /api/rooms/<room_id>/location` | Place one room, id taken from the URL |
| `GET /api/rooms/<id>` | Everything known about one node, including its last raw packet and camera URL (`<id>` = `room_id` or node id) |
| `DELETE /api/rooms/<id>`, `DELETE /api/room?id=<id>` | Remove one room, including its floor, map position and name |
| `DELETE /api/rooms?confirm=yes` | Remove every room; `&keep_layout=1` keeps placed/named rooms |
| `GET /api/log?since=<seq>` | Event log: hazards, nodes appearing or going silent, layout, floor, map and network events (RAM only, last 200) |
| `DELETE /api/log?confirm=yes` | Clear the event log |
| `OPTIONS <any path>` | CORS preflight, answers `204` |
| `UDP :5006` | Discovery beacon and `DISCOVER` replies |

### GET /api/info and the discovery beacon

`/api/info`, the UDP broadcast beacon and the reply to `DISCOVER` all carry the same object:

```json
{
  "service": "room-gateway",
  "hostname": "roomgw",
  "fw": "1.0.0",
  "ip": "192.168.1.37",
  "addr_mode": "dhcp",
  "mac": "02:80:1A:2B:3C:4D",
  "http_port": 80,
  "udp_ingest_port": 5005,
  "api": "/api/status",
  "events": "/api/events",
  "ingest_http": "/api/room",
  "uptime_ms": 45200,
  "eth": {"rx": 10234, "tx": 9876, "rx_nobuf": 0, "tx_drop": 0}
}
```

- `addr_mode` is `dhcp`, `static` or `static-fallback` (DHCP timed out).
- The MAC is derived from the chip's unique ID: it is stable per board and locally administered.
- Match on `"service":"room-gateway"` when scanning port 5006, and use the `ip` field rather than the packet's source address.
- The beacon goes to `255.255.255.255:5006` every 2 s, but only once the gateway has an IP. `DISCOVER` must be the first 8 bytes of the datagram; the reply goes back to the sender's port.

An ESP node can use the beacon to learn the gateway IP at boot instead of hard-coding it.

`/api/info` also carries `"map"`, `"persist"` (flash save state) and `"mem"`, the RAM high-water marks:

```json
"mem": {
  "ram":   {"axi": {"size": 524288, "static": 172376, "stack_room": 360000}, "dtcm": {"size": 131072, "used": 102944}, "d2": {"size": 294912, "used": 220000}},
  "stack": {"peak": 3120, "reserved": 8192},
  "lwip":  {"heap": {"size": 49152, "used": 2100, "peak": 14800, "errors": 0},
            "pools": {"TCP_PCB": {"size": 12, "used": 3, "peak": 7, "errors": 0}, "PBUF_POOL": {"size": 8, "used": 0, "peak": 2, "errors": 0}}},
  "http":  {"conns": 6, "conns_peak": 5, "evicted": 2, "refused": 0, "tx_buf": 19456, "tx_peak": 18566,
            "rx_buf": 6144, "rx_peak": 412, "status_peak": 18566},
  "log_dropped": 0
}
```

- **`errors`:** a value above 0 under `lwip` means that heap or pool ran out.
- **`evicted` / `refused`:** count the connection-slot events described under Limits.
- **Shrinking buffers:** read the peaks after a day of real use before making any buffer smaller.

### Deleting nodes: DELETE /api/rooms

A single node, by numeric `room_id` or by its string node id:

```sh
curl -X DELETE 'http://192.168.1.37/api/rooms/node-11EA54'
curl -X DELETE 'http://192.168.1.37/api/room?id=node-11EA54'   # same; ?id=1174100 also works
```

It returns `{"ok":true}`, or `404` with `{"ok":false,"error":"unknown room"}`. The room goes with its floor, map position, app-set name and any latched hazard, and the change is saved to flash about 2 s later.

All nodes at once:

```sh
curl -X DELETE 'http://192.168.1.37/api/rooms?confirm=yes'                 # {"ok":true,"removed":7,"kept":0}
curl -X DELETE 'http://192.168.1.37/api/rooms?confirm=yes&keep_layout=1'   # {"ok":true,"removed":4,"kept":3}
```

- Without `confirm=yes` nothing is changed and the reply is `400`, so a stray request cannot wipe the building.
- `keep_layout=1` keeps rooms the app placed, named or assigned a floor. They keep their name, floor and position, but their live data (people, BLE, temperature, humidity, hazard, last packet) is cleared, and they show as waiting for their node.
- Floors and floor plans are never touched.
- Active alarms are cleared too, so avoid flushing during an incident.
- A node that is still sending reappears with its next report. Deleting resets what the gateway knows; it does not stop a node.

### Node properties: GET /api/rooms/\<id>

Everything the gateway knows about one node, for a details screen or for debugging. `<id>` is the numeric `room_id` or the node id; an unknown room returns `404`.

```json
{
  "room": { "id": "node-11EA54", "room_id": 1174100, "room_name": "Lab", "floor": 1, "people_count": 1, "...": "same object as in /api/status" },
  "internal": {
    "people_source": "people_count (camera)",
    "name_locked": true, "name_default": false, "floor_locked": true,
    "source_ip": "192.168.1.50", "node_ip": null,
    "capture_url": "http://192.168.1.50/capture?id=node-11EA54",
    "first_seen_ago_ms": 812000
  },
  "last_packet": {"v":1,"id":"node-11EA54","people_count":1,"ble_count":114,"sensors":{"temp_c":26.9,"hum_pct":33},"floor":1,"room_name":"node-11EA54","online":true},
  "last_packet_bytes": 148, "last_packet_truncated": false, "last_packet_ago_ms": 700
}
```

| Field | Meaning |
| --- | --- |
| `internal.people_source` | Where `people_count` comes from: `people_count (camera)`, `ble_count`, or `none` |
| `internal.name_locked`, `floor_locked` | true when the app set the name or floor; telemetry values for them are then ignored |
| `internal.source_ip` | Address the node's packets come from (the mesh root if it forwards them) |
| `internal.node_ip` | The node's own address, if it sends `"ip"` in its telemetry |
| `internal.capture_url` | Camera snapshot URL for this node (see below), or null if no address is known |
| `last_packet` | The node's last telemetry object exactly as received, unknown keys included. It is a string, with `last_packet_truncated: true`, if the object was over 320 bytes. It is null if the node has never reported. |

### Camera snapshot: /capture?id=\<node\_id>

Nodes with a camera serve a picture at `GET /capture?id=<node_id>`, e.g. `http://192.168.1.50/capture?id=node-11EA54`. The gateway does not proxy images: take `capture_url` from `GET /api/rooms/<id>` and load it directly from the node, for example in an image view. The phone must be on the same LAN as the nodes.

- **`id`:** tells the ESP that receives the request which node's camera to answer with. With ESP-WIFI-MESH the request goes to the mesh root, which must answer for or forward to that node.
- **Address used:** the node's own `"ip"` from telemetry if it sends one, otherwise the address its packets come from.
- **Legacy numeric nodes** get `id=<room_id>`.
- **Characters outside `A-Z a-z 0-9 - . _ ~`** in a node id are percent-encoded.
- **Cache busting:** add a cache-busting parameter such as `&t=<timestamp>` to force a fresh picture.

### Event log: GET /api/log

The gateway keeps the last 200 events in RAM. When the log is full the oldest event is overwritten, and it is empty after every restart (nothing is saved to flash). It holds events only, never telemetry, so it is the timeline of what happened.

| Severity | Events |
| --- | --- |
| `alert` | Hazard raised or changed; a room with an active hazard went silent |
| `warn` | Node went silent or reported offline; room deleted; all nodes flushed; floor deleted; room table full; Ethernet link lost; flash save failed |
| `info` | Hazard cleared; new node appeared; node back online or reporting for the first time; room renamed, moved to another floor or taken off the map; placements saved; floor added or renamed; floor plan uploaded or removed; gateway online, started, or restored from flash |

```sh
curl 'http://192.168.0.102/api/log?since=0&limit=100'
```

```json
{"now_ms":1840210,"last_seq":234,"capacity":200,
 "events":[
  {"seq":228,"ago_ms":70000,"t_ms":1770210,"severity":"alert","type":"hazard","room_id":1174100,"floor":1,
   "text":"PANIC in \"node-11EA54\" (Floor 1), 2 people"},
  {"seq":231,"ago_ms":0,"t_ms":1840210,"severity":"alert","type":"stale","room_id":1174100,"floor":0,
   "text":"\"Lab\" went silent (no report for 70 s), last hazard kept: PANIC"}],
 "oldest_seq":35,"more":false}
```

- **Ordering:** events after `since` are returned, oldest first, at most `limit` (default 100, max 1000). `"more":true` means call again with `since` = the last `seq` you received.
- **Sequence numbers:** start at 1 after a boot and never repeat until the next one. Remember the last one you processed.
- **Timestamps:** the gateway has no clock. Use `ago_ms` (or `now_ms - t_ms`) and subtract it from the phone's time when the response arrived.
- **`oldest_seq`** is the oldest event still kept. If it is greater than your `since + 1`, events were overwritten before you fetched them.
- **`type`** is one of `hazard`, `clear`, `stale`, `online`, `node`, `removed`, `layout`, `floor`, `map`, `network`, `flash` or `system`. `room_id` and `floor` are null for events that are not about a room or floor.
- **When to fetch:** every status snapshot and SSE event carries `log_seq` (the newest event number), so fetch the log only when it changes. A `log_seq` smaller than the last one you saw means the gateway restarted: start again from `since=0`.
- **Clearing:** `DELETE /api/log?confirm=yes` clears the log (without `confirm=yes` it returns `400`). Sequence numbers keep counting.

## Floors, floor plans and room placement

The gateway keeps up to 6 floors, each with its own floor-plan SVG, and a `floor` plus an `(x, y)` position for each room. The app downloads each floor's plan once, then draws the rooms of the floor being shown from the `floor`, `x`, `y` and `has_coords` fields in `/api/status`.

### Floors

A floor has a number (0 = ground, 1, 2 …, −1 = basement; −10 to 99 allowed), a name of up to 23 bytes, and a plan.

- Floor 0, "Ground Floor", exists from the start. Other floors are created when you upload a plan for them, name them with `POST /api/floors/<N>`, or place a node on them. Default names are "Floor 2" and "Basement 1".
- A floor without an uploaded plan serves a placeholder: the built-in plan on floor 0, and elsewhere a generated plan that shows the floor number and name.
- A 7th floor gets `507`, whichever way it is created.
- `DELETE /api/floors/<N>` works only on a floor with no nodes on it, and never on the last floor (`409`).

```sh
curl http://192.168.1.37/api/floors
curl -X POST http://192.168.1.37/api/floors/1 -d '{"floor_name":"First Floor"}'
```

```json
{"max_floors":6,"floor_count":2,"default_floor":0,"map_max_bytes":24576,"floor_min":-10,"floor_max":99,
 "floors":[{"floor":0,"floor_name":"Ground Floor","map_bytes":4120,"has_custom_map":true,"map_version":"1c2b3a4d",
            "node_count":3,"placed_nodes":3,"floor_people":7,"unaccounted_people":0,"active_alerts":0,
            "stale_rooms":0,"max_temp_c":22.1,"floor_status":"NORMAL"}]}
```

| Floor field | Meaning |
| --- | --- |
| `floor`, `floor_name` | Number and display name; render the name as text |
| `map_bytes`, `has_custom_map`, `map_version` | Plan size, whether one was uploaded, and its CRC32 / ETag; re-download when `map_version` changes |
| `node_count`, `placed_nodes` | Rooms on this floor, and how many have coordinates |
| `floor_people`, `unaccounted_people`, `active_alerts`, `stale_rooms`, `max_temp_c` | The building totals, for this floor only |
| `floor_status` | `NORMAL`, `DEGRADED` or `CRITICAL_<HAZARD>`, as `building_status` |

### Coordinates

`x` and `y` are in the SVG's own user units, the numbers in its `viewBox`. The built-in plan uses `viewBox="0 0 800 600"`. Map them to screen pixels the same way your SVG renderer scales the plan. Values are floats, are returned rounded to 0.01, and must be within ±100000.

### Download a plan: GET /api/map?floor=N

Returns floor N's SVG as `image/svg+xml; charset=utf-8`, with an `X-Floor` header. `/api/floors/<N>/map` is the same. Without `floor` it serves floor 0, as firmware 1.0 did. An unknown floor gets `404`. Until a plan is uploaded, floor 0 serves a built-in 800 × 600 placeholder with six rooms around a corridor, and other floors a generated 800 × 600 plan showing the floor number, so the app always has something to draw.

- The reply carries `ETag: "<map_version>"`. Send it back in `If-None-Match` and an unchanged plan returns `304` with no body.
- `map_version` of each entry in `floors` (in `/api/status` and `/api/floors`) changes whenever that floor's plan changes. Re-download a plan only when it differs from the copy you hold.
- The reply has `Content-Security-Policy: default-src 'none'` and `X-Content-Type-Options: nosniff`, because the SVG is user content. Render it as an image (`<img>`, SVG `<image>`, or a native SVG view). Never insert it into a web page with `innerHTML`.

### Upload a plan: POST or PUT /api/map?floor=N

Send the raw SVG as the body, with `Content-Type: image/svg+xml` or `text/plain`.

```sh
curl -X POST --data-binary @first.svg -H 'Content-Type: image/svg+xml' \
     'http://192.168.1.37/api/map?floor=1&name=First+Floor'
```

```json
{"status":"ok","ok":true,"floor":1,"bytes_stored":3890,"map_version":"5e6f7a8b","persisted":"pending","floor_info":{"floor":1,"floor_name":"First Floor",...}}
```

- The maximum size is 24 KB per floor. Larger bodies get `413` with `"max_bytes":24576`. `floor` defaults to 0; `name` (URL-encoded, optional) names the floor. A floor out of range gets `400`; a 7th floor gets `507`.
- The body must have a `Content-Length`. Chunked uploads get `411`. `Expect: 100-continue` is supported.
- The body is streamed into memory as it arrives, so multi-packet uploads are fine.
- The gateway checks that the body looks like an SVG: an `<svg` root element, a closing `>` at the end, and no NUL bytes. Anything else gets `415` and the old plan stays.
- The old plan is served until the new one has fully arrived and passed the check. A dropped connection leaves the old plan in place.
- `503` means older plans are still being sent to clients or saved to flash. Retry after a second or two.
- `"persisted":"pending"` means the plan is in RAM and will be in flash about 2 s later.

`DELETE /api/map?floor=N` puts floor N back on its placeholder plan.

### Place rooms: POST /api/room/location

Use this when the user drops or drags one room on the map. It creates the room if it does not exist yet.

```json
{"id":"node-a1b2c3","floor":1,"room_name":"Server Room","x":310.5,"y":195.0}
```

```json
{"ok":true,"updated":1,"rejected":0,"room":{"id":"node-a1b2c3","room_id":10597059,"node_id":"node-a1b2c3","room_name":"Server Room","floor":1,...,"x":310.5,"y":195.0,"has_coords":true}}
```

| Field | Required | Meaning |
| --- | --- | --- |
| `room_id` | yes | Room to place, or the node's string id such as node-a1b2c3 (alias `id`) |
| `floor` | no | Floor number. Omitted: the room stays on its current floor (0 for a new room), so an x/y-only update never moves it. A floor that does not exist yet is created; with all 6 slots used the entry is rejected (`507`). |
| `x`, `y` | together | Position in SVG units; `null` for both takes the room off the map |
| `room_name` | no | New display name; omitted keeps the current name |
| `has_coords` | no | `false` takes the room off the map |

At least one of `x`/`y`, `room_name`, floor or a removal must be present.

### Save a whole layout: POST /api/rooms/locations

Use this for a "Save layout" button: one request for every moved room. Each object takes the same fields as above. The body can be a single object, an array, or `{"rooms":[...]}`.

```json
{"rooms":[{"id":"node-a1b2c3","floor":0,"x":245.5,"y":380.0},{"id":"node-d4e5f6","floor":1,"x":310.5,"y":195.0}]}
```

```json
{"ok":true,"updated":2,"rejected":0}
```

Invalid entries are skipped. They are counted in `rejected`, and the last reason is in `error`. The request fails with `400` only if nothing was applied, or with `507` if the room table is full. `PUT /api/rooms/{id}/location` does the same for one room, with the id taken from the URL.

### How placement and telemetry interact

- ESP telemetry never changes `x`, `y` or `has_coords`.
- ESP telemetry may carry `"floor":N`. It is used only until the app places the node or sets its floor; after that it is ignored.
- A name set from the app wins: later `room_name` values in telemetry are ignored for that room.
- A room can be placed before its node has ever reported. It shows `reported:false`, `stale:true` and state `UNKNOWN` until the first report. Until then it counts as stale, so the building shows `DEGRADED`.
- Rooms placed or named from the app are never evicted when the 32-room table is full.
- `DELETE /api/room?id=` removes the room together with its position and name.

### What survives a reboot

The floors (number, name, plan) and every placed or named room (`room_id`, node id, floor, name, `x`, `y`) are saved to the gateway's internal flash 2 s after the last change. A burst of edits costs one save. Saves alternate between two flash images, so a power cut during a save keeps the previous copy. `layout_saved` in `/api/status` is `false` while a change is not yet in flash. Live telemetry (people, hazards, temperatures) is not saved; nodes resend it. A plan and layout saved by firmware 1.0 is moved to floor 0 at the first boot of 1.1.

## Errors, limits and timing

Every error body is JSON of the form `{"ok":false,"error":"<reason>"}`, except `500`, which has an empty body.

| Status | When |
| --- | --- |
| `200` | Success |
| `204` | `OPTIONS` preflight |
| `304` | `GET /api/map` with an `If-None-Match` that matches the current plan |
| `400` | Unparsable request line, an ingest body with no valid room, or a placement request with nothing that could be applied |
| `404` | Unknown path outside `/api/`, or `DELETE` of an unknown room |
| `405` | Any path under `/api/` with a method it does not support, including unknown `/api/` paths, for example `GET /api/room` |
| `411` | A POST or PUT sent chunked, or a map upload without Content-Length |
| `413` | Request larger than 6144 bytes, or a map upload larger than 48 KB |
| `415` | A map upload that is not an SVG document; the old plan stays |
| `431` | Headers alone fill 6144 bytes |
| `500` | Response would exceed the 14 KB send buffer (should not happen with 32 rooms) |
| `503` | A map upload while the previous plan is still being sent, or a fifth `/api/events` stream |
| `507` | A placement for a new room when all 32 slots hold reporting or placed rooms |

### Limits

| Limit | Value |
| --- | --- |
| Rooms tracked | 32 |
| Room name | 32 bytes UTF-8 |
| Hazard string | 15 characters |
| HTTP request, headers plus body | 6144 bytes (map uploads are streamed and not limited by this) |
| Floors | 6 (numbers −10 to 99, names 23 bytes) |
| Floor-plan SVG | 24576 bytes (24 KB) per floor |
| Request path including query | 191 characters |
| Last raw packet kept per node | 320 bytes (longer packets are shown cut, as a string) |
| Open TCP connections (all clients) | 6. When all are in use, a new client closes the connection that has been idle longest; it is only reset if all 6 are busy sending. |
| Event log | 200 events in RAM; the oldest is overwritten, and the log is empty after a restart |
| Map coordinates | ±100000, stored to 0.01 |
| Event streams | 4 of those 6 |
| UDP ingest datagram | 1472 bytes payload; fragmented datagrams are dropped |
| Idle keep-alive connection | closed after 15 s |

HTTP/1.1 keep-alive and pipelining work; HTTP/1.0 requests are closed after the reply. Chunked request bodies are not supported, so send `Content-Length`.

### Recommended rates

| Who | Do this | Why |
| --- | --- | --- |
| ESP node | Report every 2 to 5 s | A room goes stale after 15 s of silence; this leaves room for 2 lost packets |
| ESP node | Send at once when the hazard or count changes | The phone sees it within about 150 ms |
| ESP node | Repeat a hazard in every report while it lasts | A lost UDP packet is then corrected by the next one |
| Phone app | Use `/api/events`; fall back to polling `/api/status` every 1 s | The gateway handles both easily; faster polling adds nothing |
| Phone app | Reuse one HTTP connection when polling | Only 6 connections are shared by every client |

## Code examples

### ESP32 (ESP-IDF, C): send a report over UDP

In ESP-WIFI-MESH only the root node has an IP link to the router. Child nodes pass readings to the root over the mesh, and the root sends them on, ideally batched as a JSON array.

```c
#include <math.h>
#include <stdio.h>
#include "esp_mac.h"
#include "lwip/sockets.h"

static int s_sock = -1;
static struct sockaddr_in s_gw;
static char s_node_id[16];          /* "node-a1b2c3" */

void gw_init(const char *gateway_ip)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_node_id, sizeof s_node_id, "node-%02x%02x%02x", mac[3], mac[4], mac[5]);

    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    s_gw.sin_family = AF_INET;
    s_gw.sin_port   = htons(5005);
    inet_pton(AF_INET, gateway_ip, &s_gw.sin_addr);
}

/* people_count < 0 when the node has no camera;
 * temp_c / hum_pct = NAN when that sensor is missing */
void gw_report(int people_count, int ble_count, float temp_c, float hum_pct)
{
    char buf[192];
    int  n = snprintf(buf, sizeof buf, "{\"v\":1,\"id\":\"%s\",\"ble_count\":%d", s_node_id, ble_count);
    if (people_count >= 0)
        n += snprintf(buf + n, sizeof buf - n, ",\"people_count\":%d", people_count);
    if (!isnan(temp_c) || !isnan(hum_pct)) {
        n += snprintf(buf + n, sizeof buf - n, ",\"sensors\":{");
        if (!isnan(temp_c))
            n += snprintf(buf + n, sizeof buf - n, "\"temp_c\":%.1f%s", temp_c, isnan(hum_pct) ? "" : ",");
        if (!isnan(hum_pct))
            n += snprintf(buf + n, sizeof buf - n, "\"hum_pct\":%.0f", hum_pct);
        n += snprintf(buf + n, sizeof buf - n, "}");
    }
    n += snprintf(buf + n, sizeof buf - n, "}");
    if (n > 0 && n < (int)sizeof buf) {
        sendto(s_sock, buf, n, 0, (struct sockaddr *)&s_gw, sizeof s_gw);
    }
}
```

Call `gw_report()` every 2 to 5 s and immediately when a reading changes. The id is built from the last three bytes of the node's MAC address, so `room_id` stays the same across reflashes. To report a child that dropped off the mesh, send `{"id":"node-a1b2c3","online":false}`.

### Phone app (JavaScript): live stream with polling fallback

```js
const GW = 'http://192.168.1.37';   // from discovery or settings

export function watchBuilding(onState) {
  let es = null, last = 0, stopped = false;
  const handle = s => { last = Date.now(); onState(s); };

  const open = () => {
    if (stopped) return;
    es = new EventSource(`${GW}/api/events`);
    es.addEventListener('status', e => handle(JSON.parse(e.data)));
    es.onerror = () => { es.close(); setTimeout(open, 3000); };
  };
  open();

  const timer = setInterval(async () => {
    if (Date.now() - last < 3000) return;          // stream is healthy
    try { handle(await (await fetch(`${GW}/api/status`)).json()); } catch {}
  }, 1000);

  return () => { stopped = true; es && es.close(); clearInterval(timer); };
}
```

React Native and Flutter have no built-in `EventSource`; use an SSE package, or keep only the polling part.

### Mobile platform settings

- **Android 9+** blocks plain HTTP by default. Allow cleartext traffic to the gateway (`android:usesCleartextTraffic="true"` or a network security config).
- **iOS 14+** asks the user for local network access. Add `NSLocalNetworkUsageDescription` to `Info.plist`, plus `NSAllowsLocalNetworking` under App Transport Security.

### Testing from a laptop

```sh
# find the gateway
echo -n DISCOVER | nc -u -b -w2 255.255.255.255 5006

# send reports
echo '{"room_id":101,"room_name":"Lab A","people_count":3,"hazard":"NONE"}' | nc -u -w1 192.168.1.37 5005
curl -X POST http://192.168.1.37/api/room -d '[{"room_id":102,"hazard":"FIRE"},{"room_id":103,"people_count":4}]'

# read state
curl -s http://192.168.1.37/api/status | jq
curl -N http://192.168.1.37/api/events

# clean up
curl -X DELETE 'http://192.168.1.37/api/room?id=103'
```

The repository also includes `tools/sim_esp_nodes.py`, which simulates four rooms: `python3 tools/sim_esp_nodes.py 192.168.1.37 --fire 102`.

### Debugging on the gateway

The blue user button (B1) on the Nucleo board is a debug button. Open the ST-LINK serial port (`pio device monitor`, 115200 baud).

- **Short press:** turns packet logging on or off. While it is on, the yellow LED stays lit, and every packet from the nodes (UDP :5005 and `POST /api/room`) is printed raw and as the gateway decoded it, with the room state afterwards and the reason for any rejection.
- **Long press (1.5 s):** prints the whole room table: node id, room, name, floor, people (camera or BLE), BLE devices, temperature, humidity, hazard, state, last seen and sender IP.

```
[dbg] 51234 ms UDP from 192.168.1.50:4210, 132 bytes: [{"v":1,"id":"node-11EA54","people_count":1,"ble_count":114,...}]
[dbg]   parsed id=node-11EA54 room_id=1174100 people_count=1 ble_count=114 temp_c=26.90 hum_pct=33.00 floor=1 hazard=- name="node-11EA54" -> OK
[dbg]   room now: "node-11EA54" floor 1 people 1 (camera) hazard NONE
[dbg]   => accepted 1 object(s)
```

Logging is off after every reset.
