/**
 * @file    persist.h
 * @brief   Non-volatile storage of the floor-plan SVG + room layout in
 *          internal flash (two alternating 128 KB sectors of bank 2).
 *
 * Image format (one sector):
 *   0x0000  header, one 32-byte flash word (written LAST = commit point)
 *   0x0020  room_layout_rec_t[layout_count]   (48 bytes each)
 *   0x0800  SVG bytes (svg_len, 0 = built-in default map)
 * Header and both payloads carry CRC32s; the valid image with the highest
 * sequence number wins at boot. An interrupted save leaves the other
 * sector's image intact.
 *
 * Saving is a non-blocking state machine driven from persist_poll(): sector
 * erase runs in the background (bank 2, while code runs from bank 1) and the
 * image is programmed a few flash words per call.
 */
#ifndef PERSIST_H
#define PERSIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Restore the newest valid image into map_store / room_state. */
void        persist_init(uint32_t now_ms);

/** Detect changes (debounced) and advance a running save. */
void        persist_poll(uint32_t now_ms);

/** true while there are unsaved changes or a save is running. */
bool        persist_pending(void);

/** {"enabled":..,"state":..,...} for /api/info. @return length or -1. */
int         persist_info_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* PERSIST_H */
