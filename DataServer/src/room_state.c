/**
 * @file    room_state.c
 * @brief   Room table, staleness tracking, aggregation and snprintf JSON output.
 */
#include "room_state.h"

#include "debug_log.h"
#include "json_mini.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static room_t   s_rooms[ROOM_MAX_ROOMS];
static uint32_t s_change_counter;
static uint32_t s_layout_counter;

_Static_assert(sizeof(room_layout_rec_t) == 48, "room_layout_rec_t is a flash format");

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
    return r->has_coords || r->name_locked;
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
    if (u->has_temp) {
        r->temp_c   = u->temp_c;
        r->has_temp = true;
    }
    if (u->has_people) {
        r->people_count = u->people_count;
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
        } else {
            log_printf("[clear] room %lu \"%s\": hazard cleared (was %s)\r\n",
                       (unsigned long)r->room_id, r->name, old_hazard);
        }
    }
    if (is_new) {
        log_printf("[rooms] new room %lu \"%s\" people=%u hazard=%s\r\n",
                   (unsigned long)r->room_id, r->name, r->people_count, r->hazard);
    } else if (!was_reported) {
        log_printf("[rooms] placed room %lu \"%s\" first report people=%u hazard=%s\r\n",
                   (unsigned long)r->room_id, r->name, r->people_count, r->hazard);
    } else if (was_stale && !r->stale) {
        log_printf("[rooms] room %lu back online\r\n", (unsigned long)r->room_id);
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

/* "sensors":{"temp_c":21.4,...}: unknown sensors are ignored. */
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
        }
    }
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
                u.people_count = (uint16_t)pc;
                u.has_people   = true;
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
        }
        /* unknown keys are ignored (forward compatible) */
    }
    if (it.error) {
        ctx->rejected++;
        ctx->err = "malformed object";
        return true;
    }
    if (!has_id) {
        ctx->rejected++;
        ctx->err = bad_id ? "invalid id" : "missing room_id";
        return true;
    }
    switch (room_state_apply(&u, ctx->source_ip, ctx->now_ms)) {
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
        (loc->has_xy && (!coord_ok(loc->x) || !coord_ok(loc->y)))) {
        return ROOM_UPD_INVALID;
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
    }
    if (loc->node_id[0] != '\0' && r->node_id[0] == '\0') {
        snprintf(r->node_id, sizeof r->node_id, "%s", loc->node_id);
        if (r->name_default) {
            snprintf(r->name, sizeof r->name, "%s", r->node_id);
        }
    }
    if (loc->has_name && loc->name[0] != '\0') {
        copy_name(r->name, sizeof r->name, loc->name);
        r->name_locked  = true;
        r->name_default = false;
    }
    if (loc->clear_xy) {
        r->has_coords = false;
        r->x = r->y = 0.0f;
    } else if (loc->has_xy) {
        r->x          = loc->x;
        r->y          = loc->y;
        r->has_coords = true;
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
    bool               null_x = false, null_y = false;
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
    if (!loc.has_xy && !loc.clear_xy && !loc.has_name) {
        res->rejected++;
        res->err = "nothing to update (need x and y, room_name or x:null)";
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
        o->flags   = (uint8_t)((r->has_coords ? ROOM_LAYOUT_F_COORDS : 0u) |
                               (r->name_locked ? ROOM_LAYOUT_F_NAME : 0u));
        if (r->name_locked) {
            memcpy(o->name, r->name, sizeof o->name);
        }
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
        memset(r, 0, sizeof *r);
        s_change_counter++;
        ok = true;
    }
    ROOM_STATE_UNLOCK();
    return ok;
}

void room_state_totals(uint32_t now_ms, building_totals_t *t)
{
    memset(t, 0, sizeof *t);
    ROOM_STATE_LOCK();
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        const room_t *r = &s_rooms[i];
        if (!r->in_use) {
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
        if (hazard_active(r)) {
            t->active_alerts++;
            t->blocked_rooms++;
        } else if (!stale) {
            t->safe_rooms++;
        }
    }
    ROOM_STATE_UNLOCK();
}

const char *room_state_building_status(const building_totals_t *t)
{
    if (t->active_alerts > 0) {
        return "EMERGENCY";
    }
    if (t->stale_rooms > 0) {
        return "DEGRADED";
    }
    return "NORMAL";
}

uint32_t room_state_change_counter(void)
{
    return s_change_counter;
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

    jw_printf(w, "{\"room_id\":%lu,\"node_id\":", (unsigned long)r->room_id);
    if (r->node_id[0] != '\0') {
        jw_string(w, r->node_id);
    } else {
        jw_printf(w, "null");
    }
    jw_printf(w, ",\"room_name\":");
    jw_string(w, r->name);
    jw_printf(w, ",\"temp_c\":");
    if (r->has_temp) {
        jw_coord(w, r->temp_c);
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

int room_state_to_json(char *buf, size_t cap, uint32_t now_ms, uint32_t uptime_ms,
                       const char *extra_fields)
{
    jw_t              w = {.buf = buf, .cap = cap};
    building_totals_t t;
    uint8_t           order[ROOM_MAX_ROOMS];
    size_t            n = 0;

    if (cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    room_state_totals(now_ms, &t);

    ROOM_STATE_LOCK();
    /* Sorted by room_id (insertion sort over <= 32 entries) for stable UIs. */
    for (size_t i = 0; i < ROOM_MAX_ROOMS; i++) {
        if (!s_rooms[i].in_use) {
            continue;
        }
        size_t j = n++;
        while (j > 0 && s_rooms[order[j - 1]].room_id > s_rooms[i].room_id) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = (uint8_t)i;
    }

    jw_printf(&w,
              "{%s\"gateway_uptime_ms\":%lu,\"total_people\":%lu,\"building_status\":\"%s\","
              "\"active_alerts\":%lu,\"unaccounted_people\":%lu,\"room_count\":%lu,"
              "\"safe_rooms\":%lu,\"blocked_rooms\":%lu,\"stale_rooms\":%lu,"
              "\"stale_timeout_ms\":%lu,\"rooms\":[",
              extra_fields ? extra_fields : "",
              (unsigned long)uptime_ms, (unsigned long)t.total_people,
              room_state_building_status(&t), (unsigned long)t.active_alerts,
              (unsigned long)t.unaccounted_people, (unsigned long)t.rooms,
              (unsigned long)t.safe_rooms, (unsigned long)t.blocked_rooms,
              (unsigned long)t.stale_rooms, (unsigned long)ROOM_STALE_TIMEOUT_MS);

    for (size_t k = 0; k < n; k++) {
        if (k) jw_printf(&w, ",");
        jw_room(&w, &s_rooms[order[k]], now_ms);
    }
    ROOM_STATE_UNLOCK();

    jw_printf(&w, "]}");
    return w.overflow ? -1 : (int)w.len;
}
