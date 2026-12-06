/**
 * @file    event_log.h
 * @brief   RAM-only event log (ring buffer): hazards, nodes appearing / going
 *          silent, layout and map changes, network and gateway events.
 *
 * - Events only, never raw telemetry.
 * - Fixed size (EVENT_LOG_SIZE entries, in D2 SRAM, no heap). When it is full
 *   the oldest event is overwritten. Nothing is written to flash, so the log
 *   starts empty after every reset.
 * - Every event has a sequence number (1, 2, 3 ... never reused) so clients
 *   can fetch only what is new: GET /api/log?since=<seq>.
 * - The gateway has no clock: times are milliseconds since boot, and the API
 *   reports each event's age so the client can convert it to its local time.
 *
 * Main-loop only (no locking), like the rest of the firmware.
 */
#ifndef EVENT_LOG_H
#define EVENT_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EV_INFO = 0,
    EV_WARN,
    EV_ALERT,
} ev_sev_t;

#define EV_NO_ROOM   0xFFFFFFFFu   /* event not about a room */
#define EV_NO_FLOOR  (-128)

/**
 * Add an event (printf-style text, cut to EVENT_LOG_TEXT_MAX bytes).
 * @param type  short category: "hazard", "clear", "node", "stale", "online",
 *              "removed", "layout", "floor", "map", "network", "system", "flash"
 */
void     event_log_add(ev_sev_t sev, const char *type, uint32_t room_id, int floor,
                       const char *fmt, ...) __attribute__((format(printf, 5, 6)));

/** Sequence number of the newest event (0 = none yet). */
uint32_t event_log_last_seq(void);

/**
 * {"now_ms":..,"last_seq":..,"oldest_seq":..,"capacity":..,"more":bool,
 *  "events":[{"seq":..,"ago_ms":..,"t_ms":..,"severity":"..","type":"..",
 *             "room_id":..|null,"floor":..|null,"text":".."},...]}
 * Events with seq > since, oldest first, at most `limit` of them and as many
 * as fit in buf ("more":true = ask again with since=<last seq returned>).
 * @return length, or -1 if buf is too small for the envelope.
 */
int      event_log_json(char *buf, size_t cap, uint32_t since, unsigned limit, uint32_t now_ms);

/** Suppress events while restoring saved state at boot. */
void     event_log_mute(bool on);

/** Drop every event (sequence numbers keep counting). */
void     event_log_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* EVENT_LOG_H */
