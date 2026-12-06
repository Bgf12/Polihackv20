/**
 * @file    room_state.c
 * @brief   Room table, staleness tracking, aggregation and snprintf JSON output.
 */
#include "room_state.h"

#include "debug_log.h"
#include "event_log.h"
#include "json_mini.h"
#include "map_store.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static room_t   s_rooms[ROOM_MAX_ROOMS] __attribute__((section(".d2_bss"))); /* D2 SRAM, CPU only */
static uint32_t s_change_counter;
static uint32_t s_layout_counter;
static bool     s_debug;

_Static_assert(sizeof(room_layout_rec_t) == 80, "room_layout_rec_t is a flash format");
_Static_assert(ROOM_NAME_MAX <= 32 && ROOM_NODE_ID_MAX <= 24, "layout record fields too small");

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static inline uint32_t age_ms(const room_t *r, uint32_t now_ms)
{
    return now_ms - r->last_seen_ms; /* unsigned: wrap-around safe */
}

static bool compute_stale(const room_t *r, uint32_t now_ms)
{
    return !r->online || age_ms(r, now_ms) > ROOM_STALE_TIMEOUT_MS;
}

static bool hazard_active(const room_t *r)
{
    return strcmp(r->hazard, "NONE") != 0;
}

/* Normalise a hazard string: upper-case, [A-Z0-9_] only; "", "OK", "CLEAR",
 * "SAFE" -> "NONE". Unknown hazard names are kept verbatim so new sensor
 * types (e.g. "GAS", "FLOOD") work without a firmware update. */
static void normalise_hazard(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in != '\0' && n + 1 < cap; in++) {
        char c = *in;
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
            out[n++] = c;
        } else if (c == ' ' || c == '-') {
            out[n++] = '_';
        }
    }
    out[n] = '\0';
    if (n == 0 || strcmp(out, "OK") == 0 || strcmp(out, "CLEAR") == 0 ||
        strcmp(out, "SAFE") == 0 || strcmp(out, "NORMAL") == 0) {
        snprintf(out, cap, "NONE");
    }
}

/* Strip control characters from a display name (UTF-8 is kept). */
static void sanitise_name(char *s)
{
    for (; *s != '\0'; s++) {
        if ((unsigned char)*s < 0x20u || *s == 0x7F) {
            *s = ' ';
        }
    }
}

/* Rooms the app has placed or named hold user data: never evict them. */
static bool is_configured(const room_t *r)
{
    return r->has_coords || r->name_locked || r->floor_locked;
}

/* Copy a UTF-8 name, cutting at a code-point boundary if it is too long. */
static void copy_name(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--; /* src[n] is a continuation byte */
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
    sanitise_name(dst);
}

/* Display name of a room's floor, for event texts. */
static const char *floor_name(const room_t *r)
{
    const floor_info_t *f = map_store_floor(r->floor);
    return f ? f->name : "?";
}

static room_t *find_room(uint32_t room_id)
{
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        if (s_rooms[i].in_use && s_rooms[i].room_id == room_id) {
            return &s_rooms[i];
        }
    }
    return NULL;
}

static room_t *alloc_room(uint32_t now_ms)
{
    room_t *victim = NULL;
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        if (!s_rooms[i].in_use) {
            return &s_rooms[i];
        }
    }
    /* Table full: recycle the longest-silent STALE room that has no active
     * hazard. Rooms with a live alarm are never evicted. */
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        room_t *r = &s_rooms[i];
        if (r->stale && !hazard_active(r) && !is_configured(r) &&
            (victim == NULL || age_ms(r, now_ms) > age_ms(victim, now_ms))) {
            victim = r;
        }
    }
    if (victim != NULL) {
        log_printf("[rooms] table full, evicting stale room %lu (%s)\r\n",
                   (unsigned long)victim->room_id, victim->name);
        event_log_add(EV_WARN, "node", victim->room_id, victim->floor,
                      "Room table full: silent room \"%s\" removed", victim->name);
    }
    return victim;
}

static void init_room(room_t *r, uint32_t room_id, uint32_t now_ms)
{
    memset(r, 0, sizeof *r);
    r->name_default    = true;
    r->in_use          = true;
    r->room_id         = room_id;
    r->first_seen_ms   = now_ms;
    r->last_seen_ms    = now_ms;
    r->hazard_since_ms = now_ms;
    snprintf(r->name, sizeof r->name, "Room %lu", (unsigned long)room_id);
    snprintf(r->hazard, sizeof r->hazard, "NONE");
    r->floor = (int8_t)map_store_default_floor();
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

void room_state_init(void)
{
    memset(s_rooms, 0, sizeof s_rooms);
    s_change_counter = 0;
}

room_upd_result_t room_state_apply(const room_update_t *u, uint32_t source_ip, uint32_t now_ms)
{
    room_upd_result_t res = ROOM_UPD_OK;

    ROOM_STATE_LOCK();
    room_t *r = find_room(u->room_id);
    bool    is_new = false;

    if (r == NULL) {
        r = alloc_room(now_ms);
        if (r == NULL) {
            res = ROOM_UPD_TABLE_FULL;
            goto out;
        }
        init_room(r, u->room_id, now_ms);
        r->online = true;
        is_new    = true;
    }

    bool was_stale    = r->stale;
    bool was_reported = r->reported;
    char old_hazard[ROOM_HAZARD_MAX + 1];
    memcpy(old_hazard, r->hazard, sizeof old_hazard);

    if (u->node_id[0] != '\0' && strcmp(r->node_id, u->node_id) != 0) {
        snprintf(r->node_id, sizeof r->node_id, "%s", u->node_id);
    }
    /* A name chosen in the phone app is never overwritten by telemetry. */
    if (u->has_name && u->name[0] != '\0' && !r->name_locked) {
        copy_name(r->name, sizeof r->name, u->name);
        r->name_default = false;
    } else if (r->name_default && r->node_id[0] != '\0') {
        snprintf(r->name, sizeof r->name, "%s", r->node_id); /* better than "Room 10597059" */
    }
    /* A floor announced by the node only counts until the app assigns one. */
    if (u->has_floor && !r->floor_locked && u->floor != r->floor &&
        map_store_floor_ensure(u->floor, NULL) >= 0) {
        r->floor = u->floor;
    }
    if (u->has_ble) {
        r->ble_devices = u->ble_count;
        r->has_ble     = true;
    }
    if (u->has_ip) {
        memcpy(r->node_ip, u->ip, 4);
        r->has_node_ip = true;
    }
    if (u->has_hum) {
        r->hum_pct = u->hum_pct;
        r->has_hum = true;
    }
    if (u->has_temp) {
        r->temp_c   = u->temp_c;
        r->has_temp = true;
    }
    /* people_count (camera) is the reference. ble_count is only used for
     * nodes that have never sent people_count, e.g. nodes without a camera. */
    if (u->has_people) {
        r->people_count   = u->people_count;
        r->people_counted = true;
    } else if (u->has_ble && !r->people_counted) {
        r->people_count = u->ble_count;
    }
    if (u->has_hazard) {
        normalise_hazard(u->hazard, r->hazard, sizeof r->hazard);
    }
    /* A report without "online" is itself proof of life. An explicit
     * online:false (e.g. the mesh root announcing a lost child) marks the room
     * stale immediately. */
    r->online = u->has_online ? u->online : true;
    r->last_seen_ms = now_ms;
    r->source_ip    = source_ip;
    r->reported     = true;
    r->update_count++;
    r->stale = compute_stale(r, now_ms);

    if (strcmp(old_hazard, r->hazard) != 0) {
        r->hazard_since_ms = now_ms;
        if (hazard_active(r)) {
            log_printf("[ALERT] room %lu \"%s\": %s (people=%u)\r\n",
                       (unsigned long)r->room_id, r->name, r->hazard, r->people_count);
            if (strcmp(old_hazard, "NONE") == 0) {
                event_log_add(EV_ALERT, "hazard", r->room_id, r->floor, "%s in \"%s\" (%s), %u people",
                              r->hazard, r->name, floor_name(r), r->people_count);
            } else {
                event_log_add(EV_ALERT, "hazard", r->room_id, r->floor, "%s in \"%s\" (%s), was %s",
                              r->hazard, r->name, floor_name(r), old_hazard);
            }
        } else {
            log_printf("[clear] room %lu \"%s\": hazard cleared (was %s)\r\n",
                       (unsigned long)r->room_id, r->name, old_hazard);
            event_log_add(EV_INFO, "clear", r->room_id, r->floor, "%s cleared in \"%s\" (%s)",
                          old_hazard, r->name, floor_name(r));
        }
    }
    if (is_new) {
        log_printf("[rooms] new room %lu \"%s\" people=%u hazard=%s\r\n",
                   (unsigned long)r->room_id, r->name, r->people_count, r->hazard);
        event_log_add(EV_INFO, "node", r->room_id, r->floor, "New node %s appeared on %s",
                      r->node_id[0] ? r->node_id : r->name, floor_name(r));
    } else if (!was_reported) {
        log_printf("[rooms] placed room %lu \"%s\" first report people=%u hazard=%s\r\n",
                   (unsigned long)r->room_id, r->name, r->people_count, r->hazard);
        event_log_add(EV_INFO, "node", r->room_id, r->floor, "\"%s\" reported for the first time", r->name);
    } else if (was_stale && !r->stale) {
        log_printf("[rooms] room %lu back online\r\n", (unsigned long)r->room_id);
        event_log_add(EV_INFO, "online", r->room_id, r->floor, "\"%s\" is back online", r->name);
    } else if (!was_stale && r->stale) {   /* the node itself sent "online":false */
        event_log_add(EV_WARN, "stale", r->room_id, r->floor, "\"%s\" reported offline%s%s", r->name,
                      hazard_active(r) ? ", last hazard kept: " : "", hazard_active(r) ? r->hazard : "");
    }
    s_change_counter++;

out:
    ROOM_STATE_UNLOCK();
    return res;
}

/* Keys that identify a node / room in telemetry and placement requests. */
static const char *const ID_KEYS[] = {"room_id", "id", "node_id", NULL};

static bool is_id_key(const char *key)
{
    for (const char *const *k = ID_KEYS; *k != NULL; k++) {
        if (strcmp(key, *k) == 0) return true;
    }
    return false;
}

bool room_state_parse_id(bool is_string, int64_t num, const char *str,
                         uint32_t *room_id, char *node_id, size_t node_id_cap)
{
    if (node_id_cap > 0) node_id[0] = '\0';

    if (!is_string) {
        if (num < 0 || num > 0x7FFFFFFFLL) return false;
        *room_id = (uint32_t)num;
        return true;
    }
    size_t len = strlen(str);
    if (len == 0) return false;

    /* "101": legacy numeric id sent as a string */
    size_t d = 0;
    while (d < len && str[d] >= '0' && str[d] <= '9') d++;
    if (d == len) {
        if (len > 10) return false;
        int64_t v = 0;
        for (size_t i = 0; i < len; i++) v = v * 10 + (str[i] - '0');
        if (v > 0x7FFFFFFFLL) return false;
        *room_id = (uint32_t)v;
        return true;
    }

    /* String node id: keep printable ASCII only, no quote/backslash. */
    if (len >= node_id_cap) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)str[i];
        if (c <= 0x20u || c >= 0x7Fu || c == '"' || c == '\\') return false;
        node_id[i] = (char)c;
    }
    node_id[len] = '\0';

    /* "node-" + 1..7 hex digits (the MAC suffix): use the hex value. */
    if (len > 5 && len <= 12 && strncmp(str, "node-", 5) == 0) {
        uint32_t v = 0;
        size_t   i = 5;
        for (; i < len; i++) {
            char c = str[i];
            int  h = (c >= '0' && c <= '9') ? c - '0' :
                     (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                     (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (h < 0) break;
            v = (v << 4) | (uint32_t)h;
        }
        if (i == len) {
            *room_id = v;
            return true;
        }
    }
    /* Anything else: FNV-1a, kept above every hex/numeric node id above. */
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h = (h ^ (uint8_t)str[i]) * 16777619u;
    }
    *room_id = 0x40000000u | (h & 0x3FFFFFFFu);
    return true;
}

static void set_temp(const jm_value_t *v, room_update_t *u)
{
    if (v->type == JM_NUMBER && v->numf >= -100.0 && v->numf <= 200.0) {
        u->temp_c   = (float)v->numf;
        u->has_temp = true;
    }
}

static void set_hum(const jm_value_t *v, room_update_t *u)
{
    if (v->type == JM_NUMBER && v->numf >= 0.0 && v->numf <= 100.0) {
        u->hum_pct = (float)v->numf;
        u->has_hum = true;
    }
}

/* "sensors":{"temp_c":21.4,"hum_pct":33,...}: unknown sensors are ignored. */
static void parse_sensors(const char *obj, size_t len, room_update_t *u)
{
    jm_iter_t  it;
    jm_value_t v;
    char       key[24];
    char       sval[16];
    if (!jm_obj_begin(&it, obj, len)) return;
    while (jm_obj_next(&it, key, sizeof key, &v, sval, sizeof sval)) {
        if (strcmp(key, "temp_c") == 0) {
            set_temp(&v, u);
        } else if (strcmp(key, "hum_pct") == 0) {
            set_hum(&v, u);
        }
    }
}

/* "21.40" style without printf %f (newlib float printf would pull in malloc). */
static void fmt_temp(char *out, size_t cap, float v)
{
    int32_t c = (int32_t)(v * 100.0f + (v < 0.0f ? -0.5f : 0.5f));
    int32_t a = c < 0 ? -c : c;
    snprintf(out, cap, "%s%ld.%02ld", c < 0 ? "-" : "", (long)(a / 100), (long)(a % 100));
}

/* Ingest debug: what the gateway understood from one telemetry object, and
 * what the room looks like afterwards. */
static void debug_update(const room_update_t *u, const char *err)
{
    char t[16] = "-", hm[16] = "-", fl[8] = "-", pc[8] = "-", ble[8] = "-";
    if (u->has_temp)   fmt_temp(t, sizeof t, u->temp_c);
    if (u->has_hum)    fmt_temp(hm, sizeof hm, u->hum_pct);
    if (u->has_floor)  snprintf(fl, sizeof fl, "%d", u->floor);
    if (u->has_people) snprintf(pc, sizeof pc, "%u", u->people_count);
    if (u->has_ble)    snprintf(ble, sizeof ble, "%u", u->ble_count);
    log_printf("[dbg]   parsed id=%s room_id=%lu people_count=%s ble_count=%s temp_c=%s hum_pct=%s floor=%s"
               " hazard=%s name=%s%s%s -> %s\r\n",
               u->node_id[0] ? u->node_id : "(numeric)", (unsigned long)u->room_id, pc, ble, t, hm, fl,
               u->has_hazard ? u->hazard : "-", u->has_name ? "\"" : "-",
               u->has_name ? u->name : "", u->has_name ? "\"" : "",
               err ? err : "OK");
    if (err != NULL) return;
    const room_t *r = find_room(u->room_id);
    if (r != NULL) {
        log_printf("[dbg]   room now: \"%s\" floor %d people %u%s hazard %s%s%s\r\n",
                   r->name, r->floor, r->people_count,
                   r->people_counted ? " (camera)" : " (BLE)", r->hazard,
                   (u->has_floor && r->floor != u->floor) ? " [floor from node ignored: set by app]" : "",
                   (u->has_name && r->name_locked) ? " [name from node ignored: set by app]" : "");
    }
}

/* "192.168.1.50" -> 4 bytes; false if not a dotted-quad IPv4 address. */
static bool parse_ipv4(const char *s, uint8_t out[4])
{
    for (int i = 0; i < 4; i++) {
        int v = 0, d = 0;
        while (*s >= '0' && *s <= '9' && d < 3) {
            v = v * 10 + (*s++ - '0');
            d++;
        }
        if (d == 0 || v > 255 || (i < 3 ? *s++ != '.' : *s != '\0')) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

/* Context for the JSON record callback. */
typedef struct {
    uint32_t    source_ip;
    uint32_t    now_ms;
    int         accepted;
    int         rejected;
    const char *err;
} ingest_ctx_t;

static bool ingest_object_cb(const char *obj, size_t len, void *vctx)
{
    ingest_ctx_t *ctx = (ingest_ctx_t *)vctx;
    room_update_t u;
    jm_iter_t     it;
    jm_value_t    v;
    char          key[24];
    char          sval[ROOM_NAME_MAX * 2 + 1]; /* allow for multi-byte UTF-8 */
    bool          has_id = false, bad_id = false;

    memset(&u, 0, sizeof u);
    if (!jm_obj_begin(&it, obj, len)) {
        ctx->rejected++;
        ctx->err = "malformed object";
        return true;
    }
    while (jm_obj_next(&it, key, sizeof key, &v, sval, sizeof sval)) {
        if (is_id_key(key)) {
            has_id = (v.type == JM_NUMBER || v.type == JM_STRING) &&
                     room_state_parse_id(v.type == JM_STRING, v.num, sval,
                                         &u.room_id, u.node_id, sizeof u.node_id);
            bad_id = !has_id;
        } else if (strcmp(key, "sensors") == 0 && v.type == JM_OTHER && v.raw[0] == '{') {
            parse_sensors(v.raw, v.raw_len, &u);
        } else if (strcmp(key, "temp_c") == 0) {   /* flat alias of sensors.temp_c */
            set_temp(&v, &u);
        } else if (strcmp(key, "hum_pct") == 0) {  /* flat alias of sensors.hum_pct */
            set_hum(&v, &u);
        } else if (strcmp(key, "room_name") == 0 || strcmp(key, "name") == 0) {
            if (v.type == JM_STRING) {
                snprintf(u.name, sizeof u.name, "%s", sval);
                /* snprintf may have cut a UTF-8 sequence: trim to a boundary */
                size_t n = strlen(u.name);
                if (v.str_len > n) {
                    while (n > 0 && ((unsigned char)u.name[n - 1] & 0xC0u) == 0x80u) n--;
                    if (n > 0 && ((unsigned char)u.name[n - 1] & 0x80u) != 0u) n--;
                    u.name[n] = '\0';
                }
                u.has_name = true;
            }
        } else if (strcmp(key, "people_count") == 0 || strcmp(key, "people") == 0 ||
                   strcmp(key, "ble_count") == 0) {
            if (v.type == JM_NUMBER) {
                int64_t pc = v.num;
                if (pc < 0) pc = 0;
                if (pc > 65535) pc = 65535;
                if (key[0] == 'b') {          /* ble_count */
                    u.ble_count = (uint16_t)pc;
                    u.has_ble   = true;
                } else {                      /* people_count / people (camera) */
                    u.people_count = (uint16_t)pc;
                    u.has_people   = true;
                }
            }
        } else if (strcmp(key, "hazard") == 0) {
            if (v.type == JM_STRING) {
                snprintf(u.hazard, sizeof u.hazard, "%s", sval);
                u.has_hazard = true;
            } else if (v.type == JM_NULL || v.type == JM_FALSE) {
                snprintf(u.hazard, sizeof u.hazard, "NONE");
                u.has_hazard = true;
            }
        } else if (strcmp(key, "online") == 0) {
            if (v.type == JM_TRUE || v.type == JM_FALSE) {
                u.online     = (v.type == JM_TRUE);
                u.has_online = true;
            }
        } else if (strcmp(key, "floor") == 0) {
            if (v.type == JM_NUMBER && v.numf == (double)v.num && map_store_floor_number_ok((int)v.num)) {
                u.floor     = (int8_t)v.num;
                u.has_floor = true;
            }
        } else if (strcmp(key, "ip") == 0) {   /* node's own address (mesh: differs from sender) */
            if (v.type == JM_STRING && parse_ipv4(sval, u.ip)) {
                u.has_ip = true;
            }
        }
        /* unknown keys are ignored (forward compatible) */
    }
    if (it.error) {
        ctx->rejected++;
        ctx->err = "malformed object";
        if (s_debug) log_printf("[dbg]   object REJECTED: malformed object\r\n");
        return true;
    }
    if (!has_id) {
        ctx->rejected++;
        ctx->err = bad_id ? "invalid id" : "missing room_id";
        if (s_debug) log_printf("[dbg]   object REJECTED: %s\r\n", ctx->err);
        return true;
    }
    room_upd_result_t res = room_state_apply(&u, ctx->source_ip, ctx->now_ms);
    switch (res) {
    case ROOM_UPD_OK:
        ctx->accepted++;
        break;
    case ROOM_UPD_TABLE_FULL:
        ctx->rejected++;
        ctx->err = "room table full";
        break;
    default:
        ctx->rejected++;
        ctx->err = "invalid";
        break;
    }
    if (res == ROOM_UPD_OK) {
        /* keep the object as received, for the Properties view */
        room_t *r = find_room(u.room_id);
        if (r != NULL) {
            size_t n = len < ROOM_RAW_MAX ? len : ROOM_RAW_MAX;
            memcpy(r->last_raw, obj, n);
            r->last_raw[n]  = '\0';
            r->last_raw_len = (uint16_t)(len > 65535u ? 65535u : len);
            r->last_raw_ms  = ctx->now_ms;
        }
    }
    if (s_debug) {
        debug_update(&u, res == ROOM_UPD_OK ? NULL : ctx->err);
    }
    return true;
}

int room_state_ingest_json(const char *json, size_t len, uint32_t source_ip,
                           uint32_t now_ms, const char **err)
{
    ingest_ctx_t ctx = {.source_ip = source_ip, .now_ms = now_ms};
    int objs = jm_for_each_record(json, len, ID_KEYS, ingest_object_cb, &ctx);

    if (objs < 0) {
        if (err) *err = "malformed JSON";
        return ctx.accepted > 0 ? ctx.accepted : -1;
    }
    if (objs == 0) {
        if (err) *err = "no JSON object found";
        return -1;
    }
    if (ctx.accepted == 0) {
        if (err) *err = ctx.err ? ctx.err : "no valid room";
        return -1;
    }
    if (err) *err = ctx.err; /* partial success: last error, may be NULL */
    return ctx.accepted;
}

/* ------------------------------------------------------------------------- */
/* Map placement (phone app)                                                 */
/* ------------------------------------------------------------------------- */

static bool coord_ok(float v)
{
    /* NaN fails both comparisons */
    return v >= -MAP_COORD_LIMIT && v <= MAP_COORD_LIMIT;
}

room_upd_result_t room_state_set_location(const room_location_t *loc, uint32_t now_ms)
{
    room_upd_result_t res = ROOM_UPD_OK;

    if (loc->room_id > 0x7FFFFFFFu ||
        (loc->has_xy && (!coord_ok(loc->x) || !coord_ok(loc->y))) ||
        (loc->has_floor && !map_store_floor_number_ok(loc->floor))) {
        return ROOM_UPD_INVALID;
    }
    /* Placing a node on a floor registers that floor (if a slot is free). */
    if (loc->has_floor && map_store_floor_ensure(loc->floor, NULL) < 0) {
        return ROOM_UPD_NO_FLOOR;
    }

    ROOM_STATE_LOCK();
    room_t *r = find_room(loc->room_id);
    if (r == NULL) {
        r = alloc_room(now_ms);
        if (r == NULL) {
            res = ROOM_UPD_TABLE_FULL;
            goto out;
        }
        /* Pre-configured before the node checked in: no data yet, so it is
         * stale/UNKNOWN until the first telemetry report arrives. */
        init_room(r, loc->room_id, now_ms);
        r->online = false;
        r->stale  = true;
        log_printf("[rooms] room %lu created from the map (waiting for its node)\r\n",
                   (unsigned long)loc->room_id);
        event_log_add(EV_INFO, "layout", loc->room_id, EV_NO_FLOOR, "Room %s added from the app (waiting for its node)",
                      loc->node_id[0] ? loc->node_id : r->name);
    }
    if (loc->node_id[0] != '\0' && r->node_id[0] == '\0') {
        snprintf(r->node_id, sizeof r->node_id, "%s", loc->node_id);
        if (r->name_default) {
            snprintf(r->name, sizeof r->name, "%s", r->node_id);
        }
    }
    if (loc->has_name && loc->name[0] != '\0') {
        char old[ROOM_NAME_MAX + 1];
        memcpy(old, r->name, sizeof old);
        copy_name(r->name, sizeof r->name, loc->name);
        if (strcmp(old, r->name) != 0) {
            event_log_add(EV_INFO, "layout", r->room_id, r->floor, "Renamed \"%s\" to \"%s\"", old, r->name);
        }
        r->name_locked  = true;
        r->name_default = false;
    }
    if (loc->has_floor) {
        if (r->floor != loc->floor) {
            const floor_info_t *nf = map_store_floor(loc->floor);
            event_log_add(EV_INFO, "layout", r->room_id, loc->floor, "\"%s\" moved from %s to %s",
                          r->name, floor_name(r), nf ? nf->name : "?");
        }
        r->floor        = loc->floor;
        r->floor_locked = true;
    }
    if (loc->clear_xy) {
        if (r->has_coords) {
            event_log_add(EV_INFO, "layout", r->room_id, r->floor, "\"%s\" taken off the map", r->name);
        }
        r->has_coords = false;
        r->x = r->y = 0.0f;
    } else if (loc->has_xy) {
        r->x            = loc->x;
        r->y            = loc->y;
        r->has_coords   = true;
        r->floor_locked = true;   /* placed by the app: telemetry no longer moves it */
    }
    s_layout_counter++;
    s_change_counter++;

out:
    ROOM_STATE_UNLOCK();
    return res;
}

typedef struct {
    uint32_t           default_id;
    uint32_t           now_ms;
    room_loc_result_t *res;
} loc_ctx_t;

static bool location_object_cb(const char *obj, size_t len, void *vctx)
{
    loc_ctx_t         *ctx = (loc_ctx_t *)vctx;
    room_loc_result_t *res = ctx->res;
    room_location_t    loc;
    jm_iter_t          it;
    jm_value_t         v;
    char               key[24];
    char               sval[ROOM_NAME_MAX * 2 + 1];
    bool               has_id = false, has_x = false, has_y = false;
    bool               null_x = false, null_y = false, bad_floor = false;
    double             x = 0, y = 0;

    memset(&loc, 0, sizeof loc);
    if (!jm_obj_begin(&it, obj, len)) {
        res->rejected++;
        res->err = "malformed object";
        return true;
    }
    while (jm_obj_next(&it, key, sizeof key, &v, sval, sizeof sval)) {
        if (is_id_key(key)) {
            has_id = (v.type == JM_NUMBER || v.type == JM_STRING) &&
                     room_state_parse_id(v.type == JM_STRING, v.num, sval,
                                         &loc.room_id, loc.node_id, sizeof loc.node_id);
        } else if (strcmp(key, "room_name") == 0 || strcmp(key, "name") == 0) {
            if (v.type == JM_STRING) {
                copy_name(loc.name, sizeof loc.name, sval);
                loc.has_name = true;
            }
        } else if (strcmp(key, "x") == 0) {
            if (v.type == JM_NUMBER) { x = v.numf; has_x = true; }
            else if (v.type == JM_NULL) { null_x = true; }
        } else if (strcmp(key, "y") == 0) {
            if (v.type == JM_NUMBER) { y = v.numf; has_y = true; }
            else if (v.type == JM_NULL) { null_y = true; }
        } else if (strcmp(key, "has_coords") == 0) {
            if (v.type == JM_FALSE) loc.clear_xy = true;
        } else if (strcmp(key, "floor") == 0) {
            if (v.type == JM_NUMBER && v.numf == (double)v.num && map_store_floor_number_ok((int)v.num)) {
                loc.floor     = (int8_t)v.num;
                loc.has_floor = true;
            } else if (v.type != JM_NULL) {
                bad_floor = true;
            }
        }
    }
    if (it.error) {
        res->rejected++;
        res->err = "malformed object";
        return true;
    }
    if (!has_id) {
        if (ctx->default_id == 0) {
            res->rejected++;
            res->err = "missing room_id";
            return true;
        }
        loc.room_id = ctx->default_id;
    } else if (ctx->default_id != 0 && loc.room_id != ctx->default_id) {
        res->rejected++;
        res->err = "room_id does not match the URL";
        return true;
    }
    if (bad_floor) {
        res->rejected++;
        res->err = "floor must be an integer in range";
        return true;
    }
    if (null_x && null_y) {
        loc.clear_xy = true;
    }
    if (has_x != has_y) {
        res->rejected++;
        res->err = "x and y must be sent together";
        return true;
    }
    if (has_x && !loc.clear_xy) {
        if (!(x >= -MAP_COORD_LIMIT && x <= MAP_COORD_LIMIT &&
              y >= -MAP_COORD_LIMIT && y <= MAP_COORD_LIMIT)) {
            res->rejected++;
            res->err = "coordinate out of range";
            return true;
        }
        loc.x      = (float)x;
        loc.y      = (float)y;
        loc.has_xy = true;
    }
    if (!loc.has_xy && !loc.clear_xy && !loc.has_name && !loc.has_floor) {
        res->rejected++;
        res->err = "nothing to update (need x and y, floor, room_name or x:null)";
        return true;
    }
    switch (room_state_set_location(&loc, ctx->now_ms)) {
    case ROOM_UPD_OK:
        res->updated++;
        res->last_room_id = loc.room_id;
        break;
    case ROOM_UPD_TABLE_FULL:
        res->rejected++;
        res->table_full = true;
        res->err        = "room table full";
        break;
    case ROOM_UPD_NO_FLOOR:
        res->rejected++;
        res->table_full = true;
        res->err        = "all floor slots in use (MAX_FLOORS)";
        break;
    default:
        res->rejected++;
        res->err = "invalid";
        break;
    }
    return true;
}

void room_state_location_json(const char *json, size_t len, uint32_t default_id,
                              uint32_t now_ms, room_loc_result_t *res)
{
    loc_ctx_t ctx = {.default_id = default_id, .now_ms = now_ms, .res = res};
    memset(res, 0, sizeof *res);
    int objs = jm_for_each_record(json, len, ID_KEYS, location_object_cb, &ctx);
    if (objs < 0) {
        res->err = "malformed JSON";
    } else if (objs == 0) {
        res->err = "no JSON object found";
    }
}

uint32_t room_state_layout_counter(void)
{
    return s_layout_counter;
}

size_t room_state_export_layout(room_layout_rec_t *out, size_t max)
{
    size_t n = 0;
    ROOM_STATE_LOCK();
    for (size_t i = 0; i < ROOM_MAX_ROOMS && n < max; i++) {
        const room_t *r = &s_rooms[i];
        if (!r->in_use || !is_configured(r)) {
            continue;
        }
        room_layout_rec_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->room_id = r->room_id;
        o->x       = r->x;
        o->y       = r->y;
        o->floor   = r->floor;
        o->flags   = (uint8_t)((r->has_coords ? ROOM_LAYOUT_F_COORDS : 0u) |
                               (r->name_locked ? ROOM_LAYOUT_F_NAME : 0u) |
                               (r->floor_locked ? ROOM_LAYOUT_F_FLOOR : 0u));
        if (r->name_locked) {
            memcpy(o->name, r->name, sizeof r->name);
        }
        memcpy(o->node_id, r->node_id, sizeof r->node_id);
    }
    ROOM_STATE_UNLOCK();
    return n;
}

void room_state_import_layout(const room_layout_rec_t *in, size_t n, uint32_t now_ms)
{
    for (size_t i = 0; i < n; i++) {
        room_location_t loc;
        memset(&loc, 0, sizeof loc);
        loc.room_id = in[i].room_id;
        if (in[i].flags & ROOM_LAYOUT_F_NAME) {
            memcpy(loc.name, in[i].name, sizeof loc.name);
            loc.name[ROOM_NAME_MAX] = '\0';
            loc.has_name = loc.name[0] != '\0';
        }
        /* node_id: printable ASCII only (it is emitted in JSON unescaped-safe) */
        uint32_t chk;
        char     nid[ROOM_NODE_ID_MAX + 1];
        memcpy(nid, in[i].node_id, sizeof nid - 1);
        nid[sizeof nid - 1] = '\0';
        if (nid[0] != '\0' && room_state_parse_id(true, 0, nid, &chk, loc.node_id, sizeof loc.node_id) &&
            chk != loc.room_id) {
            loc.node_id[0] = '\0';
        }
        if (in[i].flags & ROOM_LAYOUT_F_FLOOR) {
            loc.floor     = in[i].floor;
            loc.has_floor = true;
        }
        if (in[i].flags & ROOM_LAYOUT_F_COORDS) {
            loc.x      = in[i].x;
            loc.y      = in[i].y;
            loc.has_xy = true;
        }
        if (room_state_set_location(&loc, now_ms) != ROOM_UPD_OK) {
            log_printf("[rooms] could not restore layout of room %lu\r\n",
                       (unsigned long)loc.room_id);
        }
    }
}

void room_state_tick(uint32_t now_ms)
{
    ROOM_STATE_LOCK();
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        room_t *r = &s_rooms[i];
        if (!r->in_use) {
            continue;
        }
        bool st = compute_stale(r, now_ms);
        if (st != r->stale) {
            r->stale = st;
            s_change_counter++;
            if (st && r->reported) {
                log_printf("[rooms] room %lu \"%s\" STALE (%s, last seen %lu ms ago)%s\r\n",
                           (unsigned long)r->room_id, r->name,
                           r->online ? "timeout" : "reported offline",
                           (unsigned long)age_ms(r, now_ms),
                           hazard_active(r) ? " - last known hazard kept!" : "");
                if (r->online) {   /* "online":false was already logged when it arrived */
                    event_log_add(hazard_active(r) ? EV_ALERT : EV_WARN, "stale", r->room_id, r->floor,
                                  "\"%s\" went silent (no report for %lu s)%s%s", r->name,
                                  (unsigned long)(age_ms(r, now_ms) / 1000u),
                                  hazard_active(r) ? ", last hazard kept: " : "",
                                  hazard_active(r) ? r->hazard : "");
                }
            }
        }
    }
    ROOM_STATE_UNLOCK();
}

bool room_state_remove(uint32_t room_id)
{
    bool ok = false;
    ROOM_STATE_LOCK();
    room_t *r = find_room(room_id);
    if (r != NULL) {
        if (is_configured(r)) {
            s_layout_counter++;
        }
        event_log_add(EV_WARN, "removed", r->room_id, r->floor, "Room \"%s\" deleted%s%s", r->name,
                      hazard_active(r) ? ", its alarm was cleared: " : "", hazard_active(r) ? r->hazard : "");
        memset(r, 0, sizeof *r);
        s_change_counter++;
        ok = true;
    }
    ROOM_STATE_UNLOCK();
    return ok;
}

int room_state_remove_all(bool keep_layout, int *kept)
{
    int removed = 0, k = 0;
    ROOM_STATE_LOCK();
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        room_t *r = &s_rooms[i];
        if (!r->in_use) {
            continue;
        }
        if (keep_layout && is_configured(r)) {
            /* keep id, node id, name, floor, x/y; drop everything the node sent */
            room_t keep = *r;
            uint32_t now = r->last_seen_ms;
            init_room(r, keep.room_id, now);
            memcpy(r->node_id, keep.node_id, sizeof r->node_id);
            memcpy(r->name, keep.name, sizeof r->name);
            r->name_locked  = keep.name_locked;
            r->name_default = keep.name_default;
            r->floor        = keep.floor;
            r->floor_locked = keep.floor_locked;
            r->x            = keep.x;
            r->y            = keep.y;
            r->has_coords   = keep.has_coords;
            r->online       = false;   /* stale / "waiting for node" until it reports */
            r->stale        = true;
            k++;
            continue;
        }
        if (is_configured(r)) {
            s_layout_counter++;        /* placements change: save to flash */
        }
        memset(r, 0, sizeof *r);
        removed++;
    }
    s_change_counter++;
    ROOM_STATE_UNLOCK();
    if (kept) *kept = k;
    log_printf("[rooms] flush: %d room(s) removed, %d placed/named room(s) kept\r\n", removed, k);
    event_log_add(EV_WARN, "removed", EV_NO_ROOM, EV_NO_FLOOR,
                  "All nodes flushed: %d removed, %d placed/named kept (live data and alarms cleared)", removed, k);
    return removed;
}

void room_state_floor_totals(int floor, uint32_t now_ms, building_totals_t *t)
{
    memset(t, 0, sizeof *t);
    ROOM_STATE_LOCK();
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        const room_t *r = &s_rooms[i];
        if (!r->in_use || (floor != ROOM_FLOOR_ALL && r->floor != floor)) {
            continue;
        }
        bool stale = compute_stale(r, now_ms);
        t->rooms++;
        if (stale) {
            t->stale_rooms++;
            t->unaccounted_people += r->people_count;
        } else {
            t->total_people += r->people_count;
        }
        /* last-known temperature, stale nodes included: a node that burned
         * down must not make the floor look cooler */
        if (r->has_temp && (!t->has_temp || r->temp_c > t->max_temp_c)) {
            t->max_temp_c = r->temp_c;
            t->has_temp   = true;
        }
        if (hazard_active(r)) {
            t->active_alerts++;
            t->blocked_rooms++;
            /* worst hazard: FIRE first, otherwise the longest-running one */
            bool     fire = strcmp(r->hazard, "FIRE") == 0;
            uint32_t age  = now_ms - r->hazard_since_ms;
            if (t->hazard[0] == '\0' || (fire && !t->hz_fire) ||
                (fire == t->hz_fire && age > t->hz_age)) {
                memcpy(t->hazard, r->hazard, sizeof t->hazard);
                t->hz_fire = fire;
                t->hz_age  = age;
            }
        } else if (!stale) {
            t->safe_rooms++;
        }
    }
    ROOM_STATE_UNLOCK();
    if (t->active_alerts > 0) {
        snprintf(t->status, sizeof t->status, "CRITICAL_%s", t->hazard);
    } else if (t->stale_rooms > 0) {
        snprintf(t->status, sizeof t->status, "DEGRADED");
    } else {
        snprintf(t->status, sizeof t->status, "NORMAL");
    }
}

void room_state_totals(uint32_t now_ms, building_totals_t *t)
{
    room_state_floor_totals(ROOM_FLOOR_ALL, now_ms, t);
}

int room_state_floor_node_count(int floor)
{
    int n = 0;
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        n += (s_rooms[i].in_use && s_rooms[i].floor == floor) ? 1 : 0;
    }
    return n;
}

const char *room_state_building_status(const building_totals_t *t)
{
    return t->status;
}

uint32_t room_state_change_counter(void)
{
    return s_change_counter;
}

void room_state_set_debug(bool on)
{
    s_debug = on;
}

void room_state_debug_dump(uint32_t now_ms)
{
    building_totals_t t;
    room_state_totals(now_ms, &t);
    log_printf("[dbg] ===== room table: %lu room(s), %lu people, %s =====\r\n",
               (unsigned long)t.rooms, (unsigned long)t.total_people, t.status);
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        const room_t *r = &s_rooms[i];
        if (!r->in_use) continue;
        char tmp[16] = "-", hum[16] = "-", ble[8] = "-";
        if (r->has_ble) snprintf(ble, sizeof ble, "%u", r->ble_devices);
        const uint8_t *ip = (const uint8_t *)&r->source_ip; /* network byte order */
        if (r->has_temp) fmt_temp(tmp, sizeof tmp, r->temp_c);
        if (r->has_hum)  fmt_temp(hum, sizeof hum, r->hum_pct);
        log_printf("[dbg] %-12s room %-9lu \"%s\" fl %d people %u%s ble %s temp %s hum %s%% hazard %s %s"
                   " seen %lu ms ago from %u.%u.%u.%u, %lu updates%s\r\n",
                   r->node_id[0] ? r->node_id : "(numeric)", (unsigned long)r->room_id, r->name,
                   r->floor, r->people_count, r->people_counted ? "(cam)" : "(ble)", ble, tmp, hum, r->hazard,
                   hazard_active(r) ? "BLOCKED" : (compute_stale(r, now_ms) ? "STALE" : "SAFE"),
                   (unsigned long)age_ms(r, now_ms), ip[0], ip[1], ip[2], ip[3],
                   (unsigned long)r->update_count, r->reported ? "" : " (never reported)");
    }
    log_printf("[dbg] ===== end of room table =====\r\n");
}

const room_t *room_state_get_table(size_t *count)
{
    if (count) *count = ROOM_MAX_ROOMS;
    return s_rooms;
}

/* ------------------------------------------------------------------------- */
/* JSON serialisation (snprintf into caller's static buffer)                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    bool   overflow;
} jw_t;

static void jw_printf(jw_t *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jw_printf(jw_t *w, const char *fmt, ...)
{
    if (w->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->buf + w->len, w->cap - w->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= w->cap - w->len) {
        w->overflow = true;
        return;
    }
    w->len += (size_t)n;
}

static void jw_string(jw_t *w, const char *s)
{
    jw_printf(w, "\"");
    for (; *s != '\0' && !w->overflow; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            jw_printf(w, "\\%c", c);
        } else if (c < 0x20u) {
            jw_printf(w, "\\u%04x", c);
        } else {
            if (w->len + 1 >= w->cap) {
                w->overflow = true;
                return;
            }
            w->buf[w->len++] = (char)c;
            w->buf[w->len]   = '\0';
        }
    }
    jw_printf(w, "\"");
}

/* Fixed-point number (map coordinate, temperature): 2 decimals, trailing zeros trimmed (no printf %f:
 * newlib's float formatting would pull in malloc). */
static void jw_coord(jw_t *w, float v)
{
    float   a   = v < 0.0f ? -v : v;
    int32_t c   = (int32_t)(a * 100.0f + 0.5f);  /* |v| <= MAP_COORD_LIMIT: fits */
    long    ip  = (long)(c / 100);
    long    fr  = (long)(c % 100);
    const char *sg = (v < 0.0f && c != 0) ? "-" : "";
    if (fr == 0) {
        jw_printf(w, "%s%ld.0", sg, ip);
    } else if (fr % 10 == 0) {
        jw_printf(w, "%s%ld.%ld", sg, ip, fr / 10);
    } else {
        jw_printf(w, "%s%ld.%02ld", sg, ip, fr);
    }
}

static void jw_room(jw_t *w, const room_t *r, uint32_t now_ms)
{
    bool        stale = compute_stale(r, now_ms);
    bool        haz   = hazard_active(r);
    const char *state = haz ? "BLOCKED" : (stale ? "UNKNOWN" : "SAFE");

    /* "id": the node's string id, or the numeric room_id as a string for
     * legacy nodes (both are accepted back by the placement endpoints). */
    if (r->node_id[0] != '\0') {
        jw_printf(w, "{\"id\":");
        jw_string(w, r->node_id);
        jw_printf(w, ",\"room_id\":%lu,\"node_id\":", (unsigned long)r->room_id);
        jw_string(w, r->node_id);
    } else {
        jw_printf(w, "{\"id\":\"%lu\",\"room_id\":%lu,\"node_id\":null",
                  (unsigned long)r->room_id, (unsigned long)r->room_id);
    }
    jw_printf(w, ",\"room_name\":");
    jw_string(w, r->name);
    jw_printf(w, ",\"floor\":%d,\"ble_count\":%u,\"temp_c\":", r->floor, r->people_count);
    if (r->has_temp) {
        jw_coord(w, r->temp_c);
    } else {
        jw_printf(w, "null");
    }
    jw_printf(w, ",\"has_temp\":%s,\"hum_pct\":", r->has_temp ? "true" : "false");
    if (r->has_hum) {
        jw_coord(w, r->hum_pct);
    } else {
        jw_printf(w, "null");
    }
    jw_printf(w, ",\"has_hum\":%s,\"ble_devices\":", r->has_hum ? "true" : "false");
    if (r->has_ble) {
        jw_printf(w, "%u", r->ble_devices);
    } else {
        jw_printf(w, "null");
    }
    jw_printf(w,
              ",\"people_count\":%u,\"hazard\":\"%s\",\"stale\":%s,\"online\":%s,"
              "\"state\":\"%s\",\"last_seen_ago_ms\":%lu,\"hazard_for_ms\":%lu,"
              "\"updates\":%lu,\"reported\":%s,\"x\":",
              r->people_count, r->hazard, stale ? "true" : "false",
              r->online ? "true" : "false", state,
              (unsigned long)age_ms(r, now_ms),
              haz ? (unsigned long)(now_ms - r->hazard_since_ms) : 0ul,
              (unsigned long)r->update_count, r->reported ? "true" : "false");
    if (r->has_coords) {
        jw_coord(w, r->x);
        jw_printf(w, ",\"y\":");
        jw_coord(w, r->y);
        jw_printf(w, ",\"has_coords\":true}");
    } else {
        jw_printf(w, "null,\"y\":null,\"has_coords\":false}");
    }
}

int room_state_room_json(uint32_t room_id, char *buf, size_t cap, uint32_t now_ms)
{
    jw_t w = {.buf = buf, .cap = cap};
    if (cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    ROOM_STATE_LOCK();
    const room_t *r = find_room(room_id);
    if (r != NULL) {
        jw_room(&w, r, now_ms);
    }
    ROOM_STATE_UNLOCK();
    return (r == NULL || w.overflow) ? -1 : (int)w.len;
}

int room_state_room_detail_json(uint32_t room_id, char *buf, size_t cap, uint32_t now_ms)
{
    jw_t w = {.buf = buf, .cap = cap};
    if (cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    ROOM_STATE_LOCK();
    const room_t *r = find_room(room_id);
    if (r != NULL) {
        const uint8_t *ip = (const uint8_t *)&r->source_ip; /* network byte order */
        jw_printf(&w, "{\"room\":");
        jw_room(&w, r, now_ms);
        jw_printf(&w,
                  ",\"internal\":{\"people_source\":\"%s\",\"name_locked\":%s,\"name_default\":%s,"
                  "\"floor_locked\":%s,\"source_ip\":",
                  r->people_counted ? "people_count (camera)" : (r->has_ble ? "ble_count" : "none"),
                  r->name_locked ? "true" : "false", r->name_default ? "true" : "false",
                  r->floor_locked ? "true" : "false");
        if (r->source_ip != 0u) {
            jw_printf(&w, "\"%u.%u.%u.%u\"", ip[0], ip[1], ip[2], ip[3]);
        } else {
            jw_printf(&w, "null");
        }
        /* camera snapshot: GET http://<node>/capture. The node's own "ip"
         * wins; otherwise the packet's sender (correct unless a mesh root
         * forwards for it). */
        const uint8_t *cip = r->has_node_ip ? r->node_ip : (r->source_ip ? ip : NULL);
        jw_printf(&w, ",\"node_ip\":");
        if (r->has_node_ip) {
            jw_printf(&w, "\"%u.%u.%u.%u\"", r->node_ip[0], r->node_ip[1], r->node_ip[2], r->node_ip[3]);
        } else {
            jw_printf(&w, "null");
        }
        jw_printf(&w, ",\"capture_url\":");
        if (cip != NULL) {
            /* ?id= tells the receiving ESP (e.g. the mesh root) which node's
             * camera to answer with. Node ids are printable ASCII; anything
             * outside [A-Za-z0-9-._~] is percent-encoded. */
            char q[3 * ROOM_NODE_ID_MAX + 1];
            if (r->node_id[0] != '\0') {
                size_t k = 0;
                for (const char *s = r->node_id; *s != '\0' && k + 3 < sizeof q; s++) {
                    unsigned char ch = (unsigned char)*s;
                    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                        ch == '-' || ch == '.' || ch == '_' || ch == '~') {
                        q[k++] = (char)ch;
                    } else {
                        k += (size_t)snprintf(q + k, sizeof q - k, "%%%02X", ch);
                    }
                }
                q[k] = '\0';
            } else {
                snprintf(q, sizeof q, "%lu", (unsigned long)r->room_id); /* legacy numeric node */
            }
            jw_printf(&w, "\"http://%u.%u.%u.%u/capture?id=%s\"", cip[0], cip[1], cip[2], cip[3], q);
        } else {
            jw_printf(&w, "null");
        }
        jw_printf(&w, ",\"first_seen_ago_ms\":%lu},\"last_packet\":",
                  (unsigned long)(now_ms - r->first_seen_ms));
        if (r->last_raw_len == 0) {
            jw_printf(&w, "null,\"last_packet_bytes\":0,\"last_packet_ago_ms\":null}");
        } else {
            /* The object passed the JSON parser, so it is embedded verbatim;
             * if it was longer than ROOM_RAW_MAX it is sent as a (cut) string. */
            bool cut = r->last_raw_len > ROOM_RAW_MAX;
            for (const char *q = r->last_raw; *q != '\0' && !cut; q++) {
                unsigned char ch = (unsigned char)*q;
                cut = ch < 0x20u && ch != '\t' && ch != '\n' && ch != '\r'; /* not embeddable */
            }
            if (cut) {
                jw_string(&w, r->last_raw);
            } else {
                jw_printf(&w, "%s", r->last_raw);
            }
            jw_printf(&w, ",\"last_packet_bytes\":%u,\"last_packet_truncated\":%s,\"last_packet_ago_ms\":%lu}",
                      (unsigned)r->last_raw_len, cut ? "true" : "false",
                      (unsigned long)(now_ms - r->last_raw_ms));
        }
    }
    ROOM_STATE_UNLOCK();
    return (r == NULL || w.overflow) ? -1 : (int)w.len;
}

static void jw_temp(jw_t *w, const building_totals_t *t)
{
    if (t->has_temp) {
        jw_coord(w, t->max_temp_c);
    } else {
        jw_printf(w, "null");
    }
}

/* One floor summary: map metadata (map_store) + room aggregates. */
static void jw_floor(jw_t *w, const floor_info_t *f, uint32_t now_ms)
{
    building_totals_t t;
    int               placed = 0;

    room_state_floor_totals(f->number, now_ms, &t);
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        placed += (s_rooms[i].in_use && s_rooms[i].floor == f->number && s_rooms[i].has_coords) ? 1 : 0;
    }
    jw_printf(w, "{\"floor\":%d,\"floor_name\":", f->number);
    jw_string(w, f->name);
    jw_printf(w,
              ",\"map_bytes\":%lu,\"has_custom_map\":%s,\"map_version\":\"%08lx\","
              "\"node_count\":%lu,\"placed_nodes\":%d,\"floor_people\":%lu,"
              "\"unaccounted_people\":%lu,\"active_alerts\":%lu,\"stale_rooms\":%lu,\"max_temp_c\":",
              (unsigned long)map_store_bytes(f->number), f->has_custom_map ? "true" : "false",
              (unsigned long)map_store_crc(f->number), (unsigned long)t.rooms, placed,
              (unsigned long)t.total_people, (unsigned long)t.unaccounted_people,
              (unsigned long)t.active_alerts, (unsigned long)t.stale_rooms);
    jw_temp(w, &t);
    jw_printf(w, ",\"floor_status\":\"%s\"}", t.status);
}

static void jw_floors_array(jw_t *w, uint32_t now_ms)
{
    int8_t order[MAX_FLOORS];
    int    n = map_store_floor_order(order);
    jw_printf(w, "[");
    for (int k = 0; k < n; k++) {
        if (k) jw_printf(w, ",");
        jw_floor(w, map_store_floor_at(order[k]), now_ms);
    }
    jw_printf(w, "]");
}

int room_state_floors_json(char *buf, size_t cap, uint32_t now_ms)
{
    jw_t w = {.buf = buf, .cap = cap};
    if (cap == 0) return -1;
    buf[0] = '\0';
    jw_printf(&w, "{\"max_floors\":%d,\"floor_count\":%d,\"default_floor\":%d,"
                  "\"map_max_bytes\":%lu,\"floor_min\":%d,\"floor_max\":%d,\"floors\":",
              MAX_FLOORS, map_store_floor_count(), map_store_default_floor(),
              (unsigned long)MAP_FLOOR_SVG_MAX_BYTES, FLOOR_NUMBER_MIN, FLOOR_NUMBER_MAX);
    jw_floors_array(&w, now_ms);
    jw_printf(&w, "}");
    return w.overflow ? -1 : (int)w.len;
}

int room_state_floor_json(int floor, char *buf, size_t cap, uint32_t now_ms)
{
    jw_t                w = {.buf = buf, .cap = cap};
    const floor_info_t *f = map_store_floor(floor);
    if (cap == 0 || f == NULL) return -1;
    buf[0] = '\0';
    jw_floor(&w, f, now_ms);
    return w.overflow ? -1 : (int)w.len;
}

int room_state_to_json(char *buf, size_t cap, uint32_t now_ms, uint32_t uptime_ms,
                       const char *extra_fields, int floor_filter)
{
    jw_t              w = {.buf = buf, .cap = cap};
    building_totals_t t;
    uint8_t           order[ROOM_MAX_ROOMS];
    size_t            n = 0;
    int8_t            fl[MAX_FLOORS];
    int               nf;

    if (cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    room_state_totals(now_ms, &t);

    jw_printf(&w,
              "{%s\"gateway_uptime_ms\":%lu,\"total_people\":%lu,\"max_temp_c\":",
              extra_fields ? extra_fields : "",
              (unsigned long)uptime_ms, (unsigned long)t.total_people);
    jw_temp(&w, &t);
    jw_printf(&w,
              ",\"building_status\":\"%s\",\"emergency\":%s,\"alert_floors\":[",
              t.status, t.active_alerts > 0 ? "true" : "false");
    /* floors with an active hazard, for a "FIRE ON FLOOR 1" banner */
    nf = map_store_floor_order(fl);
    for (int k = 0, first = 1; k < nf; k++) {
        int fn = map_store_floor_at(fl[k])->number;
        for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
            if (s_rooms[i].in_use && s_rooms[i].floor == fn && hazard_active(&s_rooms[i])) {
                jw_printf(&w, first ? "%d" : ",%d", fn);
                first = 0;
                break;
            }
        }
    }
    jw_printf(&w,
              "],\"active_alerts\":%lu,\"unaccounted_people\":%lu,\"room_count\":%lu,"
              "\"safe_rooms\":%lu,\"blocked_rooms\":%lu,\"stale_rooms\":%lu,"
              "\"stale_timeout_ms\":%lu,\"floor_filter\":",
              (unsigned long)t.active_alerts,
              (unsigned long)t.unaccounted_people, (unsigned long)t.rooms,
              (unsigned long)t.safe_rooms, (unsigned long)t.blocked_rooms,
              (unsigned long)t.stale_rooms, (unsigned long)ROOM_STALE_TIMEOUT_MS);
    if (floor_filter == ROOM_FLOOR_ALL) {
        jw_printf(&w, "null");
    } else {
        jw_printf(&w, "%d", floor_filter);
    }
    jw_printf(&w, ",\"floors\":");
    jw_floors_array(&w, now_ms);
    jw_printf(&w, ",\"rooms\":[");

    ROOM_STATE_LOCK();
    /* Sorted by (floor, room_id) (insertion sort over <= 32 entries) for stable UIs. */
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        const room_t *r = &s_rooms[i];
        if (!r->in_use || (floor_filter != ROOM_FLOOR_ALL && r->floor != floor_filter)) {
            continue;
        }
        size_t j = n++;
        while (j > 0) {
            const room_t *p = &s_rooms[order[j - 1]];
            if (p->floor < r->floor || (p->floor == r->floor && p->room_id <= r->room_id)) break;
            order[j] = order[j - 1];
            j--;
        }
        order[j] = (uint8_t)i;
    }
    for (size_t k = 0; k < n; k++) {
        if (k) jw_printf(&w, ",");
        jw_room(&w, &s_rooms[order[k]], now_ms);
    }
    ROOM_STATE_UNLOCK();

    jw_printf(&w, "]}");
    return w.overflow ? -1 : (int)w.len;
}
