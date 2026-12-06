/**
 * @file    ethernetif.h
 * @brief   LwIP network interface for the STM32H7 ETH MAC + LAN8742A PHY (RMII),
 *          polled from the main loop (the ETH RX interrupt only wakes the core
 *          from __WFI), zero-copy RX / copy-into-DMA-buffer TX.
 */
#ifndef ETHERNETIF_H
#define ETHERNETIF_H

#include <stdbool.h>
#include "lwip/err.h"
#include "lwip/netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** netif init function for netif_add(). */
err_t ethernetif_init(struct netif *netif);

/** Drain all received frames into LwIP and recycle completed TX buffers. */
void ethernetif_input_poll(struct netif *netif);

/** true while received frames may be waiting (set by the ETH IRQ). */
bool ethernetif_rx_event(void);

/** Poll the PHY (rate-limited internally) and propagate link up/down. */
void ethernetif_link_poll(struct netif *netif, uint32_t now_ms);

/** Counters for diagnostics. */
typedef struct {
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_no_buffer;
    uint32_t tx_busy_drops;
    uint32_t tx_errors;
} ethernetif_stats_t;

const ethernetif_stats_t *ethernetif_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ETHERNETIF_H */
