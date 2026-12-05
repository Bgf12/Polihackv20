/**
 * @file    mem_stats.h
 * @brief   RAM usage and high-water marks, reported in GET /api/info ("mem").
 *
 * - Static use per RAM bank (AXI SRAM, DTCM, D2 SRAM), from linker symbols.
 * - Stack peak: the free stack area is painted with a pattern at boot; the
 *   deepest overwritten word gives the peak (cheap, no runtime cost).
 * - LwIP heap and pool peaks (LWIP_STATS), HTTP buffer peaks, connection
 *   peak / evictions / refusals, largest /api/status snapshot.
 * Use these after a day of real traffic to decide what can be made smaller.
 */
#ifndef MEM_STATS_H
#define MEM_STATS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void     mem_stats_init(void);            /* call first thing in main() */
void     mem_stats_log_boot(void);        /* one log line per RAM bank */
uint32_t mem_stats_stack_peak(void);      /* deepest stack use so far, bytes */

void     mem_stats_note_tx(size_t bytes);
void     mem_stats_note_rx(size_t bytes);
void     mem_stats_note_status(size_t bytes);
void     mem_stats_note_conns(int in_use);
void     mem_stats_note_evicted(void);
void     mem_stats_note_refused(void);

/** {"ram":{...},"stack":{...},"lwip":{...},"http":{...}}. @return length or -1. */
int      mem_stats_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* MEM_STATS_H */
