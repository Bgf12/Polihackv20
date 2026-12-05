/**
 * @file    map_store.h
 * @brief   Floor registry + per-floor floor-plan SVG storage (RAM) for
 *          /api/floors and /api/map.
 *
 * Floors: MAX_FLOORS slots. Each active slot has a floor number (0 = ground,
 * 1, 2 ..., -1 = basement), a display name and optionally an uploaded SVG.
 * Floor 0 ("Ground Floor") exists from boot; other floors are registered on
 * demand (map upload, rename, placing a node on them).
 *
 * SVG buffers: a pool of MAX_FLOORS + 1 buffers of MAP_FLOOR_SVG_MAX_BYTES in
 * ordinary cacheable AXI SRAM (.bss, never the non-cacheable ETH DMA area).
 * An upload is received into a free buffer, so a half-finished upload never
 * replaces the current map; commit just re-points the floor at the new
 * buffer. Readers (HTTP responses streaming an SVG, the flash writer) take a
 * reference; a buffer is reused only once it is unassigned and unreferenced.
 *
 * Without an uploaded map, floor 0 serves a built-in placeholder (in flash)
 * and other floors an auto-generated plan showing the floor number + name
 * (rendered by map_store_fallback_svg() into the caller's buffer).
 *
 * Main-loop only (no locking), like the rest of the firmware.
 */
#ifndef MAP_STORE_H
#define MAP_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#if MAX_FLOORS < 1 || MAX_FLOORS > 8
#error "MAX_FLOORS must be 1..8"
#endif

#define MAP_POOL_BUFFERS (MAX_FLOORS + 1)

typedef enum {
    MAP_OK = 0,
    MAP_ERR_BUSY,       /* another upload running, or no unreferenced buffer */
    MAP_ERR_TOO_LARGE,  /* > MAP_FLOOR_SVG_MAX_BYTES */
    MAP_ERR_EMPTY,
    MAP_ERR_NOT_SVG,    /* does not look like an SVG document */
    MAP_ERR_NO_UPLOAD,
    MAP_ERR_BAD_FLOOR,  /* floor number out of range */
    MAP_ERR_NO_SLOT,    /* all MAX_FLOORS slots in use */
    MAP_ERR_UNKNOWN_FLOOR,
    MAP_ERR_LAST_FLOOR, /* the last floor cannot be removed */
} map_err_t;

typedef struct {
    bool     active;
    int8_t   number;                      /* 0 = ground, -1 = basement ... */
    char     name[FLOOR_NAME_MAX + 1];
    bool     has_custom_map;
    int8_t   buf;                         /* pool index, -1 = no uploaded map */
    uint32_t svg_len;                     /* uploaded SVG bytes (0 if none) */
    uint32_t svg_crc;
    uint32_t fb_len, fb_crc;              /* built-in / generated fallback */
} floor_info_t;

/** A referenced view of a floor's SVG. Release it when done. */
typedef struct {
    const char *data;
    size_t      len;
    int         ref;      /* pool index, or -1 (flash / not referenced) */
} map_view_t;

void        map_store_init(void);

/* ---- floors ---- */

bool        map_store_floor_number_ok(int number);
/** Slot of floor `number`, or -1 if not registered. */
int         map_store_floor_find(int number);
/** Register floor `number` if needed. @return slot, or -1 (err set). */
int         map_store_floor_ensure(int number, map_err_t *err);
/** Slot info (slot 0..MAX_FLOORS-1); check ->active. */
const floor_info_t *map_store_floor_at(int slot);
const floor_info_t *map_store_floor(int number);   /* NULL if unknown */
int         map_store_floor_count(void);
/** Active slots sorted by floor number; returns count. */
int         map_store_floor_order(int8_t *slots_out);
/** Floor served by plain /api/map: 0 if registered, else the lowest. */
int         map_store_default_floor(void);
map_err_t   map_store_floor_rename(int number, const char *name);
/** Unregister a floor (the caller checks that no node is on it). */
map_err_t   map_store_floor_remove(int number);
/** Default display name: "Ground Floor", "Floor 2", "Basement 1". */
void        map_store_default_name(int number, char *out, size_t cap);

/* ---- SVG access ---- */

/**
 * Acquire floor `number`'s SVG. Returns false if the floor is unknown.
 * If the floor has no uploaded map and is not floor 0, *v gets len 0 and
 * the caller renders map_store_fallback_svg() instead.
 */
bool        map_store_acquire(int number, map_view_t *v);
void        map_store_release(map_view_t *v);
/** Render the generated placeholder of a floor. @return length or -1. */
int         map_store_fallback_svg(int number, const char *name, char *buf, size_t cap);
/** Bytes / CRC of what GET /api/map?floor= serves (uploaded or fallback). */
size_t      map_store_bytes(int number);
uint32_t    map_store_crc(int number);           /* ETag / map_version */

/* ---- uploads (one at a time) ---- */

/** Start receiving exactly len bytes for floor `number` (name may be NULL). */
map_err_t   map_store_upload_begin(int number, const char *name, size_t len);
/** Where the next upload bytes go; *space = bytes still expected. */
char       *map_store_upload_ptr(size_t *space);
void        map_store_upload_advance(size_t n);
/** All bytes received: validate, register the floor, make it its map. */
map_err_t   map_store_upload_finish(int *number_out);
void        map_store_upload_abort(void);
bool        map_store_upload_active(void);

/** Drop a floor's uploaded map (back to the placeholder). */
map_err_t   map_store_reset_default(int number);

/* ---- boot-time restore (persist.c) ---- */

/** A free buffer to read a stored SVG into (NULL if none). */
char       *map_store_restore_buffer(void);
/** Validate the buffer returned above and attach it to floor `number`. */
bool        map_store_restore_commit(int number, size_t len, uint32_t crc);

uint32_t    map_store_generation(void);  /* ++ on every floor / map change */
const char *map_store_err_str(map_err_t e);

/** CRC-32 (IEEE 802.3, as zlib). Start with crc = 0. */
uint32_t    crc32_update(uint32_t crc, const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* MAP_STORE_H */
