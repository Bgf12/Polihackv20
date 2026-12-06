/**
 * @file    lwipopts.h
 * @brief   LwIP 2.1 configuration: bare-metal (NO_SYS), raw API, IPv4 only.
 *
 * All LwIP callbacks run from the main loop (ethernetif polling + sys_check_timeouts),
 * never from interrupts, so no locking is needed (SYS_LIGHTWEIGHT_PROT = 0).
 *
 * Memory: LwIP uses its own statically allocated heap (MEM_SIZE) and fixed-size
 * memory pools; the C library heap (malloc) is never used.
 * TX frames are copied into dedicated non-cacheable DMA buffers by ethernetif.c,
 * so the LwIP heap itself can stay in cacheable AXI SRAM.
 */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H

/* ---- System ------------------------------------------------------------ */
#define NO_SYS                          1
#define SYS_LIGHTWEIGHT_PROT            0
#define LWIP_NETCONN                    0
#define LWIP_SOCKET                     0
#define LWIP_TIMERS                     1

/* ---- Memory ------------------------------------------------------------ */
#define MEM_ALIGNMENT                   4
#define MEM_SIZE                        (48 * 1024)
#define MEM_LIBC_MALLOC                 0
#define MEMP_MEM_MALLOC                 0
#define MEMP_NUM_PBUF                   32
#define MEMP_NUM_RAW_PCB                2
#define MEMP_NUM_UDP_PCB                8
#define MEMP_NUM_TCP_PCB                12
#define MEMP_NUM_TCP_PCB_LISTEN         2
#define MEMP_NUM_TCP_SEG                128
#define MEMP_NUM_SYS_TIMEOUT            (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 8)
#define PBUF_POOL_SIZE                  8
#define PBUF_POOL_BUFSIZE               1536
#define LWIP_SUPPORT_CUSTOM_PBUF        1      /* zero-copy RX DMA buffers */

/* ---- Protocols --------------------------------------------------------- */
#define LWIP_IPV4                       1
#define LWIP_IPV6                       0
#define LWIP_ARP                        1
#define LWIP_ETHERNET                   1
#define ETH_PAD_SIZE                    0
#define ARP_TABLE_SIZE                  16
#define ARP_QUEUEING                    1
#define LWIP_ICMP                       1
#define LWIP_RAW                        0
#define LWIP_DHCP                       1
#define LWIP_AUTOIP                     0
#define LWIP_IGMP                       1      /* needed for mDNS multicast */
#define LWIP_DNS                        0
#define LWIP_UDP                        1
#define LWIP_TCP                        1
#define IP_REASSEMBLY                   0
#define IP_FRAG                         0

/* ---- TCP --------------------------------------------------------------- */
#define TCP_MSS                         1460
#define TCP_SND_BUF                     (8 * TCP_MSS)
#define TCP_SND_QUEUELEN                ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define TCP_WND                         (4 * TCP_MSS)
#define LWIP_TCP_KEEPALIVE              1      /* detect vanished SSE clients */
#define TCP_LISTEN_BACKLOG              0

/* ---- Netif ------------------------------------------------------------- */
#define LWIP_NETIF_HOSTNAME             1
#define LWIP_NETIF_STATUS_CALLBACK      1
#define LWIP_NETIF_LINK_CALLBACK        1
#define LWIP_NETIF_EXT_STATUS_CALLBACK  1
#define LWIP_SINGLE_NETIF               1
#define LWIP_NUM_NETIF_CLIENT_DATA      1      /* mDNS stores per-netif state here */

/* ---- mDNS -------------------------------------------------------------- */
#define LWIP_MDNS_RESPONDER             1
#define MDNS_MAX_SERVICES               1

/* ---- Checksums: the STM32H7 MAC computes/validates them in hardware ---- */
#define CHECKSUM_GEN_IP                 0
#define CHECKSUM_GEN_UDP                0
#define CHECKSUM_GEN_TCP                0
#define CHECKSUM_GEN_ICMP               0
#define CHECKSUM_CHECK_IP               0
#define CHECKSUM_CHECK_UDP              0
#define CHECKSUM_CHECK_TCP              0
#define CHECKSUM_CHECK_ICMP             0

/* ---- Stats / debug ----------------------------------------------------- */
#define LWIP_STATS                      1   /* heap/pool high-water marks for /api/info */
#define MEM_STATS                       1
#define MEMP_STATS                      1
#define SYS_STATS                       0
#define LWIP_STATS_DISPLAY              0
/* #define LWIP_DEBUG */

/* LwIP heap and memp pools live in DTCM (see linker script .dtcm_bss): the
 * Ethernet DMA never touches them (RX uses the driver's pool in D2 SRAM, TX
 * is copied into the D2 TX buffers). */
#define LWIP_DECLARE_MEMORY_ALIGNED(variable_name, size) \
    u8_t variable_name[LWIP_MEM_ALIGN_BUFFER(size)] __attribute__((section(".dtcm_bss")))

#endif /* LWIPOPTS_H */
