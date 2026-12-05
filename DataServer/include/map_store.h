/**
 * @file    map_store.h
 * @brief   Floor-plan SVG storage (RAM, double-buffered) for GET/POST /api/map.
 *
 * Two MAP_SVG_MAX_BYTES buffers live in ordinary cacheable AXI SRAM (.bss,
 * never in the non-cacheable ETH DMA area). One is "active" (served), the
 * other receives uploads, so a half-finished upload never replaces the
 * current map. Upload commit is a pointer swap.
 *
 * Readers (HTTP responses streaming the SVG, the flash writer) take a
 * reference on the buffer they read; an upload is refused (busy) while the
 * inactive buffer is still referenced. Until a map is uploaded, a built-in
 * placeholder SVG (in flash) is served.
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

typedef enum {
    MAP_OK = 0,
    MAP_ERR_BUSY,       /* another upload running, or old buffer still being read */
    MAP_ERR_TOO_LARGE,  /* > MAP_SVG_MAX_BYTES */
    MAP_ERR_EMPTY,
    MAP_ERR_NOT_SVG,    /* does not look like an SVG document */
    MAP_ERR_NO_UPLOAD,
} map_err_t;

/** A referenced view of the current map. Release it when done. */
typedef struct {
    const char *data;
    size_t      len;
    int         ref;   /* buffer index, or -1 for the built-in default */
} map_view_t;

void        map_store_init(void);

/** Acquire the current map (takes a reference if it is a RAM buffer). */
void        map_store_acquire(map_view_t *v);
void        map_store_release(map_view_t *v);

/** Start receiving an upload of exactly len bytes. */
map_err_t   map_store_upload_begin(size_t len);
/** Where the next upload bytes go; *space = bytes still expected. */
char       *map_store_upload_ptr(size_t *space);
void        map_store_upload_advance(size_t n);
/** All bytes received: validate and make it the active map. */
map_err_t   map_store_upload_finish(void);
void        map_store_upload_abort(void);
bool        map_store_upload_active(void);

/** Go back to the built-in placeholder. */
void        map_store_reset_default(void);

/** Boot-time restore: buffer to fill, then commit len bytes of it. */
char       *map_store_restore_buffer(void);
bool        map_store_restore_commit(size_t len, uint32_t crc);

bool        map_store_is_custom(void);
size_t      map_store_bytes(void);
uint32_t    map_store_crc(void);         /* CRC32 of the served SVG (ETag) */
uint32_t    map_store_generation(void);  /* ++ on every change */
const char *map_store_err_str(map_err_t e);

/** CRC-32 (IEEE 802.3, as zlib). Start with crc = 0. */
uint32_t    crc32_update(uint32_t crc, const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* MAP_STORE_H */
