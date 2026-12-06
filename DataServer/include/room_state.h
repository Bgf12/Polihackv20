/**
 * @file    room_state.h
 * @brief   Fixed-size, heap-free table of room occupancy / hazard state.
 *
 * Concurrency model: every function here is called only from the main loop
 * (LwIP runs with NO_SYS=1 and is polled, never from interrupts), so the table
 * is never accessed concurrently. ROOM_STATE_LOCK()/UNLOCK() hooks are provided
 * should that ever change (e.g. moving to an RTOS).
 *
 * Semantics:
 *  - A room is created the first time its room_id reports in.
 *  - Fields missing from an update keep their previous value (delta updates OK).
 *  - stale  = no update for ROOM_STALE_TIMEOUT_MS, or the node reported online=false.
 *  - A room is BLOCKED while its hazard != "NONE" (a stale room keeps its last
 *    known hazard: in an emergency an alarm must not silently disappear just
 *    because the sensor node burned down).
 *  - SAFE = no hazard and not stale; UNKNOWN = no hazard but stale.
 *
 * Node identity: ESP32-S3 nodes send a string id ("node-a1b2c3"). It is
 * kept as node_id and mapped to a stable numeric room_id (see
 * room_state_parse_id()), so the map, persistence and the API keep using
 * room_id. Legacy nodes sending a numeric room_id still work.
 *
 * Map placement (set by the phone app, never by sensor telemetry):
 *  - floor is the floor number (0 = ground, -1 = basement ...) whose plan the
 *    room is drawn on; x / y are in that floor SVG's viewBox user units;
 *    has_coords=false until the app places the room.
 *  - A node may announce an initial "floor" in telemetry; it is used only
 *    until the app assigns a floor (floor_locked). Telemetry never moves or
 *    clears a position: positions are kept in RAM and saved to flash.
 *  - A name set by the app (name_locked) wins over room_name in telemetry.
 *  - The app may place a room before its node has ever reported
 *    (reported=false): the entry is kept and shows as stale/UNKNOWN until
 *    the node checks in. App-configured rooms are never evicted.
 */
#ifndef ROOM_STATE_H
#define ROOM_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ROOM_STATE_LOCK
#define ROOM_STATE_LOCK()   do { } while (0)
#define ROOM_STATE_UNLOCK() do { } while (0)
#endif

typedef struct {
    bool     in_use;
    uint32_t room_id;
    char     name[ROOM_NAME_MAX + 1];
    uint16_t people_count;                /* camera count; BLE count if the node has no camera */
    bool     people_counted;              /* node has sent people_count (camera): ble_count no longer used */
    char     hazard[ROOM_HAZARD_MAX + 1]; /* upper-case, "NONE" when clear */
    bool     online;                      /* as reported by the node */
    bool     stale;                       /* computed by room_state_tick() */
    uint32_t first_seen_ms;
    uint32_t last_seen_ms;
    uint32_t hazard_since_ms;
    uint32_t update_count;
    uint32_t source_ip;                   /* network byte order, 0 = unknown */
    uint8_t  node_ip[4];                  /* "ip" reported by the node (camera /capture) */
    bool     has_node_ip;
    /* --- map layout (owned by the phone app) --- */
    float    x, y;                        /* SVG viewBox units */
    bool     has_coords;
    bool     name_locked;                 /* name set by the app */
    bool     reported;                    /* node has sent telemetry at least once */
    bool     name_default;                /* name is the generated placeholder */
    /* --- node identity + sensors (telemetry schema v1) --- */
    char     node_id[ROOM_NODE_ID_MAX + 1]; /* "" for legacy numeric nodes */
    float    temp_c;                      /* sensors.temp_c */
    bool     has_temp;
    float    hum_pct;                     /* sensors.hum_pct, relative humidity % */
    bool     has_hum;
    uint16_t ble_devices;                 /* raw ble_count as sent by the node */
    bool     has_ble;
    /* --- last telemetry object exactly as received (Properties view) --- */
    char     last_raw[ROOM_RAW_MAX + 1];
    uint16_t last_raw_len;                /* bytes received (may exceed what is kept) */
    uint32_t last_raw_ms;
    /* --- floor --- */
    int8_t   floor;                       /* floor number, default 0 */
    bool     floor_locked;                /* floor set by the app */
} room_t;

/** Placement update from the app (POST /api/room/location). */
typedef struct {
    uint32_t room_id;
    char     node_id[ROOM_NODE_ID_MAX + 1]; /* "" if addressed by number */
    bool     has_name;
    char     name[ROOM_NAME_MAX + 1];
    bool     has_xy;                      /* set x/y (and has_coords=true) */
    bool     clear_xy;                    /* remove from the map */
    float    x, y;
    bool     has_floor;                   /* omitted: keep the current floor */
    int8_t   floor;
} room_location_t;

/** Record persisted to flash for each app-configured room (format v2). */
typedef struct {
    uint32_t room_id;
    float    x, y;
    uint8_t  flags;                       /* ROOM_LAYOUT_F_* */
    int8_t   floor;
    uint8_t  reserved[2];
    char     name[32 + 1];                /* locked name (ROOM_NAME_MAX <= 32) */
    char     node_id[24 + 1];             /* string node id, "" if numeric */
    uint8_t  reserved2[6];
} room_layout_rec_t;                      /* 80 bytes */

#define ROOM_LAYOUT_F_COORDS 0x01u
#define ROOM_LAYOUT_F_NAME   0x02u
#define ROOM_LAYOUT_F_FLOOR  0x04u

/** Sentinel for "all floors" in room_state_to_json(). */
#define ROOM_FLOOR_ALL       1000

typedef struct {
    uint32_t rooms;
    uint32_t total_people;       /* people in rooms that are not stale */
    uint32_t unaccounted_people; /* last-known people in stale rooms */
    uint32_t active_alerts;      /* rooms with hazard != NONE */
    uint32_t safe_rooms;
    uint32_t blocked_rooms;
    uint32_t stale_rooms;
    bool     has_temp;
    float    max_temp_c;         /* hottest last-known temperature */
    char     hazard[ROOM_HAZARD_MAX + 1]; /* worst active hazard ("" if none) */
    char     status[32];         /* NORMAL | DEGRADED | CRITICAL_<HAZARD> */
    /* internal: hazard selection */
    bool     hz_fire;
    uint32_t hz_age;
} building_totals_t;

/** Partial update as decoded from one JSON object. */
typedef struct {
    uint32_t room_id;
    char     node_id[ROOM_NODE_ID_MAX + 1]; /* "" if the node sent a numeric id */
    bool     has_name, has_people, has_ble, has_hazard, has_online, has_temp, has_hum, has_floor;
    float    hum_pct;
    int8_t   floor;                       /* optional initial floor from the node */
    bool     has_ip;                      /* optional own IPv4 ("ip"), for /capture */
    uint8_t  ip[4];
    char     name[ROOM_NAME_MAX + 1];
    uint16_t people_count;                /* people_count / people (camera count) */
    uint16_t ble_count;                   /* BLE devices seen: fallback occupancy */
    char     hazard[ROOM_HAZARD_MAX + 1];
    bool     online;
    float    temp_c;
} room_update_t;

typedef enum {
    ROOM_UPD_OK = 0,
    ROOM_UPD_TABLE_FULL,
    ROOM_UPD_INVALID,
    ROOM_UPD_NO_FLOOR,      /* floor not registered and no free floor slot */
} room_upd_result_t;

/** Result of a location (placement) request. */
typedef struct {
    int         updated;      /* rooms changed */
    int         rejected;     /* objects skipped */
    bool        table_full;   /* at least one rejection was "table full" / no floor slot */
    uint32_t    last_room_id; /* id of the last room updated */
    const char *err;          /* last error (static string) or NULL */
} room_loc_result_t;

void              room_state_init(void);

/**
 * Map an id value to a room_id:
 *  - a number, or a string of digits     -> that number (legacy nodes)
 *  - "node-" + 1..7 hex digits           -> that hex value ("node-a1b2c3" -> 10597059)
 *  - any other string                    -> FNV-1a hash in 0x40000000..0x7FFFFFFF
 * String ids are copied (printable ASCII only) to node_id ("" for numbers).
 * @return false if the value cannot be an id.
 */
bool room_state_parse_id(bool is_string, int64_t num, const char *str,
                         uint32_t *room_id, char *node_id, size_t node_id_cap);

/** Apply one update; now_ms = HAL_GetTick(). */
room_upd_result_t room_state_apply(const room_update_t *u, uint32_t source_ip, uint32_t now_ms);

/**
 * Parse a JSON payload (single object, array of objects or {"rooms":[...]})
 * and apply every room update in it.
 * @param accepted  number of rooms applied
 * @param err       short static error string on failure (may be NULL)
 * @return number of rooms accepted (>=0), or -1 if nothing valid was found.
 */
int  room_state_ingest_json(const char *json, size_t len, uint32_t source_ip,
                            uint32_t now_ms, const char **err);

/** Apply one placement from the app (creates the room if needed). */
room_upd_result_t room_state_set_location(const room_location_t *loc, uint32_t now_ms);

/**
 * Parse placement JSON from the app and apply it. Accepts one object, an array
 * or {"rooms":[...]}; each object: room_id, x, y, optional room_name.
 * "x":null / "y":null (or "has_coords":false) removes the room from the map.
 * @param default_id  used when an object has no room_id (PUT /api/rooms/{id}/location);
 *                    0 = room_id required.
 */
void room_state_location_json(const char *json, size_t len, uint32_t default_id,
                              uint32_t now_ms, room_loc_result_t *res);

/** Serialize one room as a JSON object. @return length, or -1 (unknown / too small). */
int  room_state_room_json(uint32_t room_id, char *buf, size_t cap, uint32_t now_ms);

/**
 * Everything known about one room for GET /api/rooms/<id>: the room object,
 * internal flags, and the last telemetry object exactly as the node sent it.
 * @return length, or -1 (unknown room / too small).
 */
int  room_state_room_detail_json(uint32_t room_id, char *buf, size_t cap, uint32_t now_ms);

/** Incremented whenever app-owned layout data (coords, locked names) changes. */
uint32_t room_state_layout_counter(void);

/** Copy every app-configured room into out[]; returns the number written. */
size_t room_state_export_layout(room_layout_rec_t *out, size_t max);

/** Re-create app-configured rooms at boot (as not-yet-reported). */
void   room_state_import_layout(const room_layout_rec_t *in, size_t n, uint32_t now_ms);

/** Recompute stale flags; logs transitions. Call periodically (e.g. 4 Hz). */
void room_state_tick(uint32_t now_ms);

/** Remove a room (returns false if unknown). */
bool room_state_remove(uint32_t room_id);

/**
 * Remove every room. keep_layout = true keeps rooms the app placed, named or
 * assigned a floor (only their live sensor data is cleared: they show as
 * "waiting for node" until it reports again).
 * @return rooms removed; *kept = rooms kept (may be NULL).
 */
int  room_state_remove_all(bool keep_layout, int *kept);

/** Building-wide aggregate. */
void room_state_totals(uint32_t now_ms, building_totals_t *out);

/** Aggregate of the rooms on one floor (ROOM_FLOOR_ALL = whole building). */
void room_state_floor_totals(int floor, uint32_t now_ms, building_totals_t *out);

/** Rooms (nodes) assigned to a floor. */
int  room_state_floor_node_count(int floor);

/**
 * "NORMAL" | "DEGRADED" (some rooms stale) | "CRITICAL_<HAZARD>" (any active
 * hazard, e.g. CRITICAL_FIRE; FIRE wins, otherwise the longest-running one).
 */
const char *room_state_building_status(const building_totals_t *t);

/** Incremented on every visible change (new data, stale transition, ...). */
uint32_t room_state_change_counter(void);

/**
 * Serialize the full snapshot as JSON into buf using snprintf only.
 * Building totals and the per-floor summaries always cover every floor;
 * floor_filter (or ROOM_FLOOR_ALL) only limits the "rooms" array.
 * @param extra_fields  pre-formatted `"key":value,` pairs inserted at the top
 *                      level (e.g. map info), or NULL.
 * @return length written (excluding NUL), or -1 if buf was too small.
 */
int room_state_to_json(char *buf, size_t cap, uint32_t now_ms, uint32_t uptime_ms,
                       const char *extra_fields, int floor_filter);

/** {"max_floors":..,"floors":[...]} for GET /api/floors. @return length or -1. */
int room_state_floors_json(char *buf, size_t cap, uint32_t now_ms);

/** One floor summary object. @return length, or -1 (unknown floor / too small). */
int room_state_floor_json(int floor, char *buf, size_t cap, uint32_t now_ms);

/** Ingest debug mode (user button): log every decoded telemetry object. */
void room_state_set_debug(bool on);

/** Print the whole room table to the debug UART. */
void room_state_debug_dump(uint32_t now_ms);

/** Read-only access for debug printing. */
const room_t *room_state_get_table(size_t *count);

#ifdef __cplusplus
}
#endif

#endif /* ROOM_STATE_H */
