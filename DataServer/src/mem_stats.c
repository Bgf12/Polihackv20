/**
 * @file    mem_stats.c
 * @brief   RAM usage and high-water marks. See mem_stats.h.
 */
#include "mem_stats.h"

#include "app_config.h"
#include "debug_log.h"

#include "lwip/memp.h"
#include "lwip/stats.h"
#include "stm32h7xx_hal.h"

#include <stdio.h>

#define PAINT          0xA5C3A5C3u
#define HEAP_MARGIN    4096u      /* left unpainted above `end` for newlib's small heap */
#define SP_MARGIN      256u       /* not painted below the live stack pointer */

extern uint8_t _estack[], _end[];
extern uint8_t __d2_bss_start[], __d2_bss_end[], __dtcm_bss_start[], __dtcm_bss_end[];

#define AXI_BASE   0x24000000u
#define AXI_SIZE   (512u * 1024u)
#define DTCM_BASE  0x20000000u
#define DTCM_SIZE  (128u * 1024u)
#define D2_BASE    0x30000000u
#define D2_SIZE    (288u * 1024u)

#if LWIP_STATS && MEMP_STATS
/* Pool names (stats_mem.name only exists with LWIP_DEBUG). */
static const char *const POOL_NAMES[] = {
#define LWIP_MEMPOOL(name, num, size, desc) #name,
#include "lwip/priv/memp_std.h"
};
#endif

static uint32_t *s_paint_lo, *s_paint_hi;
static uint32_t  s_tx_peak, s_rx_peak, s_status_peak, s_evicted, s_refused;
static int       s_conns_peak;

void mem_stats_init(void)
{
    uintptr_t lo = ((uintptr_t)_end + HEAP_MARGIN + 3u) & ~(uintptr_t)3u;
    uintptr_t hi = (__get_MSP() - SP_MARGIN) & ~(uintptr_t)3u;
    if (hi <= lo) {
        return;
    }
    s_paint_lo = (uint32_t *)lo;
    s_paint_hi = (uint32_t *)hi;
    for (volatile uint32_t *p = s_paint_lo; p < s_paint_hi; p++) {
        *p = PAINT;
    }
}

uint32_t mem_stats_stack_peak(void)
{
    if (s_paint_lo == NULL) {
        return 0;
    }
    const volatile uint32_t *p = s_paint_lo;
    while (p < s_paint_hi && *p == PAINT) {
        p++;
    }
    return (uint32_t)((uintptr_t)_estack - (uintptr_t)p);
}

static uint32_t axi_static(void)  { return (uint32_t)((uintptr_t)_end - AXI_BASE); }
static uint32_t dtcm_used(void)   { return (uint32_t)((uintptr_t)__dtcm_bss_end - DTCM_BASE); }
static uint32_t d2_used(void)     { return (uint32_t)((uintptr_t)__d2_bss_end - D2_BASE); }

void mem_stats_log_boot(void)
{
    log_printf("[sys] RAM: AXI %lu/%lu KB static (rest = stack), DTCM %lu/%lu KB, D2 %lu/%lu KB "
               "(ETH DMA + floor plans + rooms)\r\n",
               (unsigned long)(axi_static() / 1024u), (unsigned long)(AXI_SIZE / 1024u),
               (unsigned long)(dtcm_used() / 1024u), (unsigned long)(DTCM_SIZE / 1024u),
               (unsigned long)(d2_used() / 1024u), (unsigned long)(D2_SIZE / 1024u));
}

void mem_stats_note_tx(size_t n)     { if (n > s_tx_peak) s_tx_peak = (uint32_t)n; }
void mem_stats_note_rx(size_t n)     { if (n > s_rx_peak) s_rx_peak = (uint32_t)n; }
void mem_stats_note_status(size_t n) { if (n > s_status_peak) s_status_peak = (uint32_t)n; }
void mem_stats_note_conns(int n)     { if (n > s_conns_peak) s_conns_peak = n; }
void mem_stats_note_evicted(void)    { s_evicted++; }
void mem_stats_note_refused(void)    { s_refused++; }

int mem_stats_json(char *buf, size_t cap)
{
    size_t n = 0;
    int    k;
#define PUT(...)                                                         \
    do {                                                                 \
        k = snprintf(buf + n, cap - n, __VA_ARGS__);                     \
        if (k < 0 || (size_t)k >= cap - n) return -1;                    \
        n += (size_t)k;                                                  \
    } while (0)

    PUT("{\"ram\":{\"axi\":{\"size\":%lu,\"static\":%lu,\"stack_room\":%lu},"
        "\"dtcm\":{\"size\":%lu,\"used\":%lu},\"d2\":{\"size\":%lu,\"used\":%lu}},",
        (unsigned long)AXI_SIZE, (unsigned long)axi_static(),
        (unsigned long)((uintptr_t)_estack - (uintptr_t)_end - HEAP_MARGIN),
        (unsigned long)DTCM_SIZE, (unsigned long)dtcm_used(),
        (unsigned long)D2_SIZE, (unsigned long)d2_used());
    PUT("\"stack\":{\"peak\":%lu,\"reserved\":%lu},",
        (unsigned long)mem_stats_stack_peak(), (unsigned long)0x2000u);
#if LWIP_STATS && MEM_STATS && MEMP_STATS
    PUT("\"lwip\":{\"heap\":{\"size\":%lu,\"used\":%lu,\"peak\":%lu,\"errors\":%lu},\"pools\":{",
        (unsigned long)lwip_stats.mem.avail, (unsigned long)lwip_stats.mem.used,
        (unsigned long)lwip_stats.mem.max, (unsigned long)lwip_stats.mem.err);
    for (int i = 0; i < MEMP_MAX; i++) {
        const struct stats_mem *m = lwip_stats.memp[i];
        if (m == NULL) continue;
        PUT("%s\"%s\":{\"size\":%lu,\"used\":%lu,\"peak\":%lu,\"errors\":%lu}", i ? "," : "",
            POOL_NAMES[i], (unsigned long)m->avail, (unsigned long)m->used,
            (unsigned long)m->max, (unsigned long)m->err);
    }
    PUT("}},");
#endif
    PUT("\"http\":{\"conns\":%d,\"conns_peak\":%d,\"evicted\":%lu,\"refused\":%lu,"
        "\"tx_buf\":%lu,\"tx_peak\":%lu,\"rx_buf\":%lu,\"rx_peak\":%lu,\"status_peak\":%lu},"
        "\"log_dropped\":%lu}",
        HTTP_MAX_CONNS, s_conns_peak, (unsigned long)s_evicted, (unsigned long)s_refused,
        (unsigned long)HTTP_TX_BUF_SIZE, (unsigned long)s_tx_peak,
        (unsigned long)HTTP_RX_BUF_SIZE, (unsigned long)s_rx_peak,
        (unsigned long)s_status_peak, (unsigned long)debug_log_dropped());
#undef PUT
    return (int)n;
}
