/**
 * @file    ethernetif.c
 * @brief   LwIP <-> STM32H7 HAL ETH glue (STM32CubeH7 >= 1.10 "new" ETH driver).
 *
 * Memory / cache coherency (Cortex-M7 D-cache):
 *   - DMA descriptors  -> section .RxDescripSection/.TxDescripSection
 *                         (D2 SRAM 0x30000000, MPU: Device, non-cacheable)
 *   - RX buffer pool   -> section .eth_buffers (MPU: Normal, non-cacheable)
 *   - TX bounce buffers-> section .eth_buffers (MPU: Normal, non-cacheable)
 *   The CPU therefore never sees stale cache lines for DMA data, and no
 *   SCB_Clean/InvalidateDCache calls are needed. See main.c: mpu_config().
 *
 * RX is zero-copy: each DMA buffer is wrapped in a pbuf_custom that returns the
 * buffer to our free list when LwIP frees the pbuf.
 * TX copies each outgoing pbuf chain into one of ETH_TX_DESC_CNT bounce
 * buffers. That keeps the LwIP heap in cacheable RAM and makes TX immune to
 * pbufs that reference flash or DTCM (which the ETH DMA cannot read).
 *
 * The driver is fully polled: the ETH interrupt is not used.
 */
#include "ethernetif.h"

#include "debug_log.h"
#include "lan8742.h"
#include "stm32h7xx_hal.h"

#include "lwip/etharp.h"
#include "lwip/igmp.h"
#include "lwip/opt.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"

#include <stddef.h>
#include <string.h>

#define IFNAME0 's'
#define IFNAME1 't'

#define ETH_RX_BUFFER_SIZE 1536u /* multiple of 32 (cache line) and of 4 (DMA) */
#define ETH_RX_BUFFER_CNT  12u   /* > ETH_RX_DESC_CNT so LwIP may hold some */
#define ETH_TX_BUFFER_SIZE 1536u
#define ETH_MAX_FRAME      1524u /* 1514 + VLAN headroom */

#define PHY_POLL_INTERVAL_MS 500u

/* ------------------------------------------------------------------------- */
/* DMA memory (non-cacheable D2 SRAM, see linker script + MPU)               */
/* ------------------------------------------------------------------------- */
ETH_DMADescTypeDef DMARxDscrTab[ETH_RX_DESC_CNT] __attribute__((section(".RxDescripSection"), aligned(32)));
ETH_DMADescTypeDef DMATxDscrTab[ETH_TX_DESC_CNT] __attribute__((section(".TxDescripSection"), aligned(32)));

typedef struct {
    struct pbuf_custom pbuf_custom;  /* must be first */
    uint8_t            buff[ETH_RX_BUFFER_SIZE] __attribute__((aligned(32)));
} rx_buff_t;

static rx_buff_t s_rx_pool[ETH_RX_BUFFER_CNT] __attribute__((section(".eth_buffers"), aligned(32)));
static uint8_t   s_tx_buf[ETH_TX_DESC_CNT][ETH_TX_BUFFER_SIZE] __attribute__((section(".eth_buffers"), aligned(32)));

/* RX free list (indices into s_rx_pool) */
static uint8_t s_rx_free[ETH_RX_BUFFER_CNT];
static uint8_t s_rx_free_cnt;

/* TX slot ownership. The HAL hands back pData on completion; we pass a pointer
 * into s_tx_tag[] so the callback can recover the slot index. */
static volatile uint8_t s_tx_busy[ETH_TX_DESC_CNT];
static uint32_t         s_tx_tag[ETH_TX_DESC_CNT];

ETH_HandleTypeDef            heth;
static ETH_TxPacketConfigTypeDef s_tx_config;
static lan8742_Object_t      s_phy;
static ethernetif_stats_t    s_stats;
static uint32_t              s_last_phy_poll;
/* Set by the ETH IRQ when a frame arrives, cleared when the RX ring is
 * drained: the main loop must not sleep while it is set. */
static volatile bool         s_rx_event;

/* ------------------------------------------------------------------------- */
/* RX buffer pool                                                            */
/* ------------------------------------------------------------------------- */

static void rx_pool_init(void)
{
    memset(s_rx_pool, 0, sizeof s_rx_pool);
    for (uint8_t i = 0; i < ETH_RX_BUFFER_CNT; i++) {
        s_rx_free[i] = i;
    }
    s_rx_free_cnt = ETH_RX_BUFFER_CNT;
}

/* Called by LwIP (pbuf_free) when the stack is done with an RX buffer. */
static void rx_pbuf_free(struct pbuf *p)
{
    rx_buff_t *rb  = (rx_buff_t *)(void *)p; /* pbuf_custom is first member */
    size_t     idx = (size_t)(rb - s_rx_pool);
    if (idx < ETH_RX_BUFFER_CNT && s_rx_free_cnt < ETH_RX_BUFFER_CNT) {
        s_rx_free[s_rx_free_cnt++] = (uint8_t)idx;
    }
}

/* HAL weak callback: provide a fresh RX buffer for a DMA descriptor. */
void HAL_ETH_RxAllocateCallback(uint8_t **buff)
{
    if (s_rx_free_cnt == 0u) {
        s_stats.rx_no_buffer++;
        *buff = NULL; /* HAL retries on the next HAL_ETH_ReadData() */
        return;
    }
    rx_buff_t *rb = &s_rx_pool[s_rx_free[--s_rx_free_cnt]];
    rb->pbuf_custom.custom_free_function = rx_pbuf_free;
    pbuf_alloced_custom(PBUF_RAW, 0, PBUF_REF, &rb->pbuf_custom, rb->buff, ETH_RX_BUFFER_SIZE);
    *buff = rb->buff;
}

/* HAL weak callback: chain the buffers of one received frame into a pbuf list. */
void HAL_ETH_RxLinkCallback(void **pStart, void **pEnd, uint8_t *buff, uint16_t Length)
{
    struct pbuf **ppStart = (struct pbuf **)pStart;
    struct pbuf **ppEnd   = (struct pbuf **)pEnd;
    struct pbuf  *p       = (struct pbuf *)(void *)(buff - offsetof(rx_buff_t, buff));

    p->next    = NULL;
    p->tot_len = 0;
    p->len     = Length;

    if (*ppStart == NULL) {
        *ppStart = p;
    } else {
        (*ppEnd)->next = p;
    }
    *ppEnd = p;

    for (p = *ppStart; p != NULL; p = p->next) {
        p->tot_len = (u16_t)(p->tot_len + Length);
    }
}

/* HAL weak callback: a TX descriptor completed -> its bounce buffer is free. */
void HAL_ETH_TxFreeCallback(uint32_t *buff)
{
    size_t idx = (size_t)(buff - s_tx_tag);
    if (idx < ETH_TX_DESC_CNT) {
        s_tx_busy[idx] = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* LAN8742 bus I/O (MDIO through the ETH MAC)                                */
/* ------------------------------------------------------------------------- */

static int32_t phy_io_init(void)
{
    HAL_ETH_SetMDIOClockRange(&heth);
    return 0;
}
static int32_t phy_io_deinit(void) { return 0; }
static int32_t phy_io_read(uint32_t addr, uint32_t reg, uint32_t *val)
{
    return HAL_ETH_ReadPHYRegister(&heth, addr, reg, val) == HAL_OK ? 0 : -1;
}
static int32_t phy_io_write(uint32_t addr, uint32_t reg, uint32_t val)
{
    return HAL_ETH_WritePHYRegister(&heth, addr, reg, val) == HAL_OK ? 0 : -1;
}
static int32_t phy_io_tick(void) { return (int32_t)HAL_GetTick(); }

static lan8742_IOCtx_t s_phy_io = {phy_io_init, phy_io_deinit, phy_io_write, phy_io_read, phy_io_tick};

/* ------------------------------------------------------------------------- */
/* MSP: clocks + RMII pins for NUCLEO-H753ZI                                 */
/*   PA1  REF_CLK   PA2 MDIO    PA7 CRS_DV   PC1 MDC                         */
/*   PC4  RXD0      PC5 RXD1    PG11 TX_EN   PG13 TXD0   PB13 TXD1           */
/* ------------------------------------------------------------------------- */
void HAL_ETH_MspInit(ETH_HandleTypeDef *h)
{
    GPIO_InitTypeDef g = {0};
    (void)h;

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF11_ETH;

    g.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_7;
    HAL_GPIO_Init(GPIOA, &g);
    g.Pin = GPIO_PIN_13;
    HAL_GPIO_Init(GPIOB, &g);
    g.Pin = GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5;
    HAL_GPIO_Init(GPIOC, &g);
    g.Pin = GPIO_PIN_11 | GPIO_PIN_13;
    HAL_GPIO_Init(GPIOG, &g);

    __HAL_RCC_ETH1MAC_CLK_ENABLE();
    __HAL_RCC_ETH1TX_CLK_ENABLE();
    __HAL_RCC_ETH1RX_CLK_ENABLE();
}

/* ------------------------------------------------------------------------- */
/* LwIP netif                                                                */
/* ------------------------------------------------------------------------- */

static void low_level_init(struct netif *netif)
{
    static uint8_t mac[6];

    /* Locally administered, unique MAC derived from the 96-bit device UID. */
    uint32_t uid0 = HAL_GetUIDw0(), uid1 = HAL_GetUIDw1(), uid2 = HAL_GetUIDw2();
    uint32_t h    = uid0 ^ (uid1 * 2654435761u) ^ (uid2 * 40503u);
    mac[0] = 0x02;                  /* locally administered, unicast */
    mac[1] = 0x80;
    mac[2] = (uint8_t)(uid2 >> 8);
    mac[3] = (uint8_t)(h >> 16);
    mac[4] = (uint8_t)(h >> 8);
    mac[5] = (uint8_t)h;

    rx_pool_init();
    memset(s_tx_buf, 0, sizeof s_tx_buf);
    memset((void *)s_tx_busy, 0, sizeof s_tx_busy);

    heth.Instance            = ETH;
    heth.Init.MACAddr        = mac;
    heth.Init.MediaInterface = HAL_ETH_RMII_MODE;
    heth.Init.TxDesc         = DMATxDscrTab;
    heth.Init.RxDesc         = DMARxDscrTab;
    heth.Init.RxBuffLen      = ETH_RX_BUFFER_SIZE;

    if (HAL_ETH_Init(&heth) != HAL_OK) {
        log_printf("[eth] HAL_ETH_Init FAILED (err=0x%08lx) - check RMII clock / PHY\r\n",
                   (unsigned long)heth.ErrorCode);
    }

    /* Accept all multicast so mDNS (224.0.0.251) reaches LwIP. */
    ETH_MACFilterConfigTypeDef filt;
    HAL_ETH_GetMACFilterConfig(&heth, &filt);
    filt.PassAllMulticast = ENABLE;
    HAL_ETH_SetMACFilterConfig(&heth, &filt);

    memset(&s_tx_config, 0, sizeof s_tx_config);
    s_tx_config.Attributes   = ETH_TX_PACKETS_FEATURES_CSUM | ETH_TX_PACKETS_FEATURES_CRCPAD;
    s_tx_config.ChecksumCtrl = ETH_CHECKSUM_IPHDR_PAYLOAD_INSERT_PHDR_CALC;
    s_tx_config.CRCPadCtrl   = ETH_CRC_PAD_INSERT;

    netif->hwaddr_len = ETH_HWADDR_LEN;
    memcpy(netif->hwaddr, mac, 6);
    netif->mtu   = 1500;
    netif->flags |= NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_IGMP;

    log_printf("[eth] MAC %02X:%02X:%02X:%02X:%02X:%02X\r\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    /* PHY: LAN8742A (address auto-detected, 0 on the Nucleo). */
    LAN8742_RegisterBusIO(&s_phy, &s_phy_io);
    if (LAN8742_Init(&s_phy) != LAN8742_STATUS_OK) {
        log_printf("[eth] LAN8742 init FAILED - PHY not responding on MDIO\r\n");
    } else {
        log_printf("[eth] LAN8742 PHY found at address %lu\r\n", (unsigned long)s_phy.DevAddr);
    }
    s_last_phy_poll = HAL_GetTick() - PHY_POLL_INTERVAL_MS; /* poll immediately */

    /* ETH IRQ, used ONLY to wake the core from __WFI() when a frame arrives;
     * frames are still read by ethernetif_input_poll() in the main loop. */
    HAL_NVIC_SetPriority(ETH_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(ETH_IRQn);
}

/* Start MAC/DMA with "interrupt on completion" set in the RX descriptors
 * (RxDescList.ItMode) and only the RX + normal-summary interrupts enabled.
 * HAL_ETH_Start_IT is not used: it would also enable TX/error interrupts and
 * hand frame handling to IRQ callbacks. */
static void eth_start(void)
{
    heth.RxDescList.ItMode = 1U;
    HAL_ETH_Start(&heth);
    __HAL_ETH_DMA_ENABLE_IT(&heth, ETH_DMACIER_NIE | ETH_DMACIER_RIE);
    s_rx_event = true; /* look at the ring at least once */
}

/* Wake-up only: acknowledge the RX interrupt and flag that there is work. */
void ETH_IRQHandler(void)
{
    uint32_t sr = ETH->DMACSR;
    ETH->DMACSR = sr & (ETH_DMACSR_RI | ETH_DMACSR_NIS); /* write 1 to clear */
    s_rx_event  = true;
}

bool ethernetif_rx_event(void)
{
    return s_rx_event;
}

static err_t low_level_output(struct netif *netif, struct pbuf *p)
{
    (void)netif;

    /* Reclaim bounce buffers of frames that finished transmitting. */
    HAL_ETH_ReleaseTxPacket(&heth);

    if (p->tot_len > ETH_TX_BUFFER_SIZE) {
        s_stats.tx_errors++;
        return ERR_BUF;
    }

    int slot = -1;
    for (int i = 0; i < (int)ETH_TX_DESC_CNT; i++) {
        if (!s_tx_busy[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        s_stats.tx_busy_drops++; /* TCP will retransmit; UDP drop is acceptable */
        return ERR_MEM;
    }

    uint16_t len = pbuf_copy_partial(p, s_tx_buf[slot], p->tot_len, 0);

    ETH_BufferTypeDef txbuf = {.buffer = s_tx_buf[slot], .len = len, .next = NULL};
    s_tx_config.Length   = len;
    s_tx_config.TxBuffer = &txbuf;
    s_tx_config.pData    = &s_tx_tag[slot];

    s_tx_busy[slot] = 1;
    /* "_IT" variant only means "don't wait for completion"; the ETH IRQ is not
     * enabled. Completion is detected by HAL_ETH_ReleaseTxPacket() polling. */
    if (HAL_ETH_Transmit_IT(&heth, &s_tx_config) != HAL_OK) {
        s_tx_busy[slot] = 0;
        s_stats.tx_errors++;
        return ERR_IF;
    }
    s_stats.tx_frames++;
    return ERR_OK;
}

void ethernetif_input_poll(struct netif *netif)
{
    struct pbuf *p = NULL;

    if (heth.gState != HAL_ETH_STATE_STARTED) {
        s_rx_event = false;
        return;
    }
    /* Clear BEFORE reading: a frame that lands after this sets it again
     * (from the IRQ), so the main loop will not sleep on it. */
    s_rx_event = false;
    /* Bounded loop: never starve the rest of the main loop under a flood. */
    for (int n = 0; n < 16; n++) {
        if (HAL_ETH_ReadData(&heth, (void **)&p) != HAL_OK || p == NULL) {
            break;
        }
        if (n == 15) {
            s_rx_event = true; /* budget used up: frames may remain, don't sleep */
        }
        s_stats.rx_frames++;
        if (netif->input(p, netif) != ERR_OK) {
            pbuf_free(p);
        }
        p = NULL;
    }
    HAL_ETH_ReleaseTxPacket(&heth);
}

void ethernetif_link_poll(struct netif *netif, uint32_t now_ms)
{
    if (now_ms - s_last_phy_poll < PHY_POLL_INTERVAL_MS) {
        return;
    }
    s_last_phy_poll = now_ms;

    int32_t st = LAN8742_GetLinkState(&s_phy);

    if (netif_is_link_up(netif) && st <= LAN8742_STATUS_LINK_DOWN) {
        log_printf("[eth] link DOWN\r\n");
        HAL_ETH_Stop(&heth);
        netif_set_down(netif);
        netif_set_link_down(netif);
        return;
    }

    if (!netif_is_link_up(netif) && st > LAN8742_STATUS_LINK_DOWN) {
        uint32_t    speed, duplex;
        const char *desc;
        switch (st) {
        case LAN8742_STATUS_100MBITS_FULLDUPLEX: speed = ETH_SPEED_100M; duplex = ETH_FULLDUPLEX_MODE; desc = "100M full"; break;
        case LAN8742_STATUS_100MBITS_HALFDUPLEX: speed = ETH_SPEED_100M; duplex = ETH_HALFDUPLEX_MODE; desc = "100M half"; break;
        case LAN8742_STATUS_10MBITS_FULLDUPLEX:  speed = ETH_SPEED_10M;  duplex = ETH_FULLDUPLEX_MODE; desc = "10M full";  break;
        case LAN8742_STATUS_10MBITS_HALFDUPLEX:  speed = ETH_SPEED_10M;  duplex = ETH_HALFDUPLEX_MODE; desc = "10M half";  break;
        default: return; /* auto-negotiation still running */
        }

        ETH_MACConfigTypeDef mac;
        HAL_ETH_GetMACConfig(&heth, &mac);
        mac.DuplexMode = duplex;
        mac.Speed      = speed;
        HAL_ETH_SetMACConfig(&heth, &mac);
        eth_start();

        log_printf("[eth] link UP (%s)\r\n", desc);
        netif_set_up(netif);
        netif_set_link_up(netif);
    }
}

err_t ethernetif_init(struct netif *netif)
{
    netif->name[0]    = IFNAME0;
    netif->name[1]    = IFNAME1;
    netif->output     = etharp_output;
    netif->linkoutput = low_level_output;
    low_level_init(netif);
    return ERR_OK;
}

const ethernetif_stats_t *ethernetif_stats(void)
{
    return &s_stats;
}

/* LwIP NO_SYS time base. */
u32_t sys_now(void)
{
    return HAL_GetTick();
}
