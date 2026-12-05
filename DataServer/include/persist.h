/**
 * @file    persist.h
 * @brief   Non-volatile storage of the floors, their floor-plan SVGs and the
 *          room layout in internal flash (two alternating images in bank 2).
 *
 * Image format v2 ("RGW2"), one image = PERSIST_SECTORS_PER_IMAGE sectors:
 *   0x0000  header, one 32-byte flash word (written LAST = commit point)
 *   0x0020  floor_rec_t[floor_count]          (48 bytes: number, name, SVG offset/len/CRC)
 *   0x0200  room_layout_rec_t[layout_count]   (80 bytes: room, floor, x/y, name, node id)
 *   0x1000  per-floor SVGs, each at a 32-byte aligned offset
 * Header and every payload carry CRC32s; the valid image with the highest
 * sequence number wins at boot. An interrupted save leaves the other
 * image intact. A v1 image (single map, firmware 1.0) is migrated at boot:
 * its map becomes floor 0 and every placed room goes to floor 0.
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
