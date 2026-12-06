/**
 * @file    main.c
 * @brief   NUCLEO-H753ZI room-occupancy & disaster gateway.
 *
 *   ESP32 rooms --(ESP-WIFI-MESH)--> Wi-Fi router <--(Ethernet)-- this board
 *                                        ^
 *                      phone app --------+  (HTTP REST / SSE on port 80)
 *
 * Boot sequence:
 *   1. MPU: make D2 SRAM ETH DMA memory non-cacheable, then enable I/D-cache
 *   2. HAL, 400 MHz clock tree (from HSI, independent of solder bridges)
 *   3. Debug UART (ST-LINK VCP, 115200 8N1), LEDs
 *   4. Room table, floor-plan store, restore map/layout from flash,
 *      LwIP + Ethernet + services
 *   5. Super-loop: everything is polled, nothing blocks. At the end of each
 *      pass the core enters Sleep (__WFI) until the next interrupt: SysTick
 *      (1 ms) or a received Ethernet frame. Core Sleep only (SLEEPDEEP=0):
 *      clocks, ETH DMA, RMII and UART keep running; no clock is changed.
 *
 * LEDs: LD1 green  = heartbeat (fast blink: no IP yet, slow blink: online)
 *       LD2 yellow = flashes on every accepted room update
 *                    (debug mode: ON, blinks OFF on every update)
 *       LD3 red    = ON while any room reports a hazard
 *
 * User button B1 (blue) = debug button:
 *       short press = ingest debug ON/OFF: every packet received from the ESPs
 *                     (UDP :5005 and POST /api/room) is printed on the debug
 *                     UART, raw and as decoded, with the resulting room state
 *       long press  = (>= DEBUG_LONG_PRESS_MS) print the whole room table
 */
#include "stm32h7xx_hal.h"

#include "app_config.h"
#include "debug_log.h"
#include "ethernetif.h"
#include "event_log.h"
#include "map_store.h"
#include "net_server.h"
#include "mem_stats.h"
#include "persist.h"
#include "room_state.h"

#include <stdlib.h>
#include <string.h>

/* NUCLEO-H753ZI user LEDs */
#define LED_GREEN_PORT  GPIOB
#define LED_GREEN_PIN   GPIO_PIN_0
#define LED_YELLOW_PORT GPIOE
#define LED_YELLOW_PIN  GPIO_PIN_1
#define LED_RED_PORT    GPIOB
#define LED_RED_PIN     GPIO_PIN_14

/* NUCLEO-H753ZI user button B1: PC13, active high (external pull-down) */
#define BTN_PORT        GPIOC
#define BTN_PIN         GPIO_PIN_13
#define BTN_DEBOUNCE_MS 30u

/* Linker symbols for the ETH DMA region (see linker script). */
extern uint8_t __eth_desc_start[], __eth_buf_end[];
/* CPU-only NOLOAD sections outside AXI SRAM: not cleared by the startup code. */
extern uint8_t __d2_bss_start[], __d2_bss_end[], __dtcm_bss_start[], __dtcm_bss_end[];

static void mpu_config(void);
static void system_clock_config(void);
static void leds_init(void);
static void button_poll(uint32_t now);
static void error_handler(const char *what);

/* ------------------------------------------------------------------------- */

int main(void)
{
    mpu_config();
    SCB_EnableICache();
    SCB_EnableDCache();

    HAL_Init();
    system_clock_config();

    /* D2 SRAM1/2/3 clocks (ETH DMA memory). Sections are NOLOAD, so clear them
     * here rather than in the startup code. */
    __HAL_RCC_D2SRAM1_CLK_ENABLE();
    __HAL_RCC_D2SRAM2_CLK_ENABLE();
    __HAL_RCC_D2SRAM3_CLK_ENABLE();
    memset(__eth_desc_start, 0, (size_t)(__eth_buf_end - __eth_desc_start));
    memset(__d2_bss_start, 0, (size_t)(__d2_bss_end - __d2_bss_start));
    memset(__dtcm_bss_start, 0, (size_t)(__dtcm_bss_end - __dtcm_bss_start));
    mem_stats_init();              /* paint the free stack for peak measurement */

    debug_log_init();
    leds_init();

    log_printf("\r\n\r\n*** Room occupancy & disaster gateway v%s (%s %s) ***\r\n",
               GATEWAY_FW_VERSION, __DATE__, __TIME__);
    log_printf("[sys] SYSCLK %lu MHz, HCLK %lu MHz, D-cache on, ETH DMA @0x%08lx (non-cacheable)\r\n",
               (unsigned long)(HAL_RCC_GetSysClockFreq() / 1000000u),
               (unsigned long)(HAL_RCC_GetHCLKFreq() / 1000000u),
               (unsigned long)(uintptr_t)__eth_desc_start);
    mem_stats_log_boot();
    log_printf("[sys] rooms max %d, stale after %lu ms\r\n",
               ROOM_MAX_ROOMS, (unsigned long)ROOM_STALE_TIMEOUT_MS);

    /* Seed LwIP's rand() (DHCP xid, mDNS, TCP ISN) from the unique device ID. */
    srand(HAL_GetUIDw0() ^ HAL_GetUIDw1() ^ HAL_GetUIDw2() ^ SysTick->VAL);

    event_log_add(EV_INFO, "system", EV_NO_ROOM, EV_NO_FLOOR, "Gateway started (firmware %s)", GATEWAY_FW_VERSION);
    room_state_init();
    map_store_init();
    persist_init(HAL_GetTick());   /* restore saved floor plan + room placements */
    net_server_init();

    /* Low power: __WFI() must give core Sleep, never Stop/DeepSleep (which
     * would stop the bus clocks, ETH DMA and RMII). */
    CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk | SCB_SCR_SLEEPONEXIT_Msk);

    uint32_t last_room_tick = 0, last_led = 0, last_status = 0, last_alarm = 0, yellow_off_at = 0;
    uint32_t last_ingest = 0;

    for (;;) {
        uint32_t now = HAL_GetTick();

        net_server_poll(now);   /* ETH RX/TX, LwIP timers, HTTP, UDP, SSE */
        persist_poll(now);      /* background flash save of map + layout */
        debug_log_poll();       /* drain UART ring without blocking */
        button_poll(now);       /* user button = debug button */

        if (now - last_room_tick >= 250u) {
            last_room_tick = now;
            room_state_tick(now);
        }

        /* --- LEDs ------------------------------------------------------- */
        uint32_t period = net_server_has_ip() ? 500u : 100u;
        if (now - last_led >= period) {
            last_led = now;
            HAL_GPIO_TogglePin(LED_GREEN_PORT, LED_GREEN_PIN);
        }
        uint32_t ing = net_server_ingest_count();
        /* normal: flash ON per update; debug mode: steady ON, flash OFF per update */
        bool dbg = net_server_ingest_debug();
        if (ing != last_ingest) {
            last_ingest = ing;
            HAL_GPIO_WritePin(LED_YELLOW_PORT, LED_YELLOW_PIN, dbg ? GPIO_PIN_RESET : GPIO_PIN_SET);
            yellow_off_at = now + (dbg ? 80u : 30u);
        }
        if ((int32_t)(now - yellow_off_at) >= 0) {
            HAL_GPIO_WritePin(LED_YELLOW_PORT, LED_YELLOW_PIN, dbg ? GPIO_PIN_SET : GPIO_PIN_RESET);
        }

        /* --- Alarm LED (100 ms) + periodic status line -------------------- */
        if (now - last_alarm >= 100u) {
            last_alarm = now;
            building_totals_t t;
            room_state_totals(now, &t);
            HAL_GPIO_WritePin(LED_RED_PORT, LED_RED_PIN,
                              t.active_alerts ? GPIO_PIN_SET : GPIO_PIN_RESET);
        }
        if (now - last_status >= STATUS_PRINT_INTERVAL_MS) {
            last_status = now;
            building_totals_t t;
            room_state_totals(now, &t);
            log_printf("[status] up %lus | link %s | ip %s (%s) | rooms %lu | people %lu"
                       " | alerts %lu | stale %lu | %s\r\n",
                       (unsigned long)(now / 1000u), net_server_link_up() ? "up" : "DOWN",
                       net_server_ip_str(), net_server_addr_mode(), (unsigned long)t.rooms,
                       (unsigned long)t.total_people, (unsigned long)t.active_alerts,
                       (unsigned long)t.stale_rooms, room_state_building_status(&t));
        }

        /* --- Idle: core Sleep until the next interrupt --------------------
         * Everything above has run. Interrupts are masked (PRIMASK) while
         * checking for pending frames, so an ETH IRQ arriving between the
         * check and __WFI() cannot be lost: a pending IRQ still wakes WFI,
         * and its handler runs right after __enable_irq(). Worst-case added
         * latency for anything else is one SysTick (1 ms); the 16-byte UART
         * TX FIFO (~1.4 ms at 115200) is refilled before it runs dry. */
        __disable_irq();
        if (!ethernetif_rx_event()) {
            __DSB();
            __ISB();
            __WFI();
        }
        __enable_irq();
    }
}

/* ------------------------------------------------------------------------- */
/* MPU: Cortex-M7 cache vs. Ethernet DMA coherency                           */
/* ------------------------------------------------------------------------- */
static void mpu_config(void)
{
    MPU_Region_InitTypeDef r = {0};

    HAL_MPU_Disable();

    /* Region 0: background "no access" for 0x60000000-0xDFFFFFFF (FMC/QSPI
     * windows) to stop speculative reads to unpopulated external memory. */
    r.Enable           = MPU_REGION_ENABLE;
    r.Number           = MPU_REGION_NUMBER0;
    r.BaseAddress      = 0x00000000u;
    r.Size             = MPU_REGION_SIZE_4GB;
    r.SubRegionDisable = 0x87;
    r.TypeExtField     = MPU_TEX_LEVEL0;
    r.AccessPermission = MPU_REGION_NO_ACCESS;
    r.DisableExec      = MPU_INSTRUCTION_ACCESS_DISABLE;
    r.IsShareable      = MPU_ACCESS_SHAREABLE;
    r.IsCacheable      = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable     = MPU_ACCESS_NOT_BUFFERABLE;
    HAL_MPU_ConfigRegion(&r);

    /* Region 1: D2 SRAM 0x30000000, 32 KB -> Normal memory, NON-cacheable
     * (TEX=1, C=0, B=0). Holds the RX pool and TX bounce buffers. */
    r.Number           = MPU_REGION_NUMBER1;
    r.BaseAddress      = 0x30000000u;
    r.Size             = MPU_REGION_SIZE_32KB;
    r.SubRegionDisable = 0x00;
    r.TypeExtField     = MPU_TEX_LEVEL1;
    r.AccessPermission = MPU_REGION_FULL_ACCESS;
    r.DisableExec      = MPU_INSTRUCTION_ACCESS_DISABLE;
    r.IsShareable      = MPU_ACCESS_NOT_SHAREABLE;
    r.IsCacheable      = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable     = MPU_ACCESS_NOT_BUFFERABLE;
    HAL_MPU_ConfigRegion(&r);

    /* Region 2 (higher number = higher priority): first 1 KB -> Device memory
     * (TEX=0, C=0, B=1, shareable) for the DMA descriptors, per ST AN4838/AN4839. */
    r.Number           = MPU_REGION_NUMBER2;
    r.BaseAddress      = 0x30000000u;
    r.Size             = MPU_REGION_SIZE_1KB;
    r.TypeExtField     = MPU_TEX_LEVEL0;
    r.IsShareable      = MPU_ACCESS_SHAREABLE;
    r.IsCacheable      = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable     = MPU_ACCESS_BUFFERABLE;
    HAL_MPU_ConfigRegion(&r);

    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
}

/* ------------------------------------------------------------------------- */
/* Clock: HSI 64 MHz -> PLL1 -> 400 MHz SYSCLK, 200 MHz HCLK, 100 MHz APBs    */
/* (HSI keeps us independent of the ST-LINK MCO solder bridge; Ethernet      */
/*  timing comes from the PHY's own 50 MHz REF_CLK.)                          */
/* ------------------------------------------------------------------------- */
static void system_clock_config(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
    while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {
    }

    osc.OscillatorType      = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState            = RCC_HSI_DIV1;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState        = RCC_PLL_ON;
    osc.PLL.PLLSource       = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLM            = 4;   /* 64 / 4  = 16 MHz ref */
    osc.PLL.PLLN            = 50;  /* 16 * 50 = 800 MHz VCO */
    osc.PLL.PLLP            = 2;   /* 400 MHz SYSCLK */
    osc.PLL.PLLQ            = 4;   /* 200 MHz */
    osc.PLL.PLLR            = 2;
    osc.PLL.PLLRGE          = RCC_PLL1VCIRANGE_3;
    osc.PLL.PLLVCOSEL       = RCC_PLL1VCOWIDE;
    osc.PLL.PLLFRACN        = 0;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
        error_handler("RCC osc");
    }

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 |
                    RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1 | RCC_CLOCKTYPE_D1PCLK1;
    clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;
    clk.AHBCLKDivider  = RCC_HCLK_DIV2;
    clk.APB3CLKDivider = RCC_APB3_DIV2;
    clk.APB1CLKDivider = RCC_APB1_DIV2;
    clk.APB2CLKDivider = RCC_APB2_DIV2;
    clk.APB4CLKDivider = RCC_APB4_DIV2;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_4) != HAL_OK) {
        error_handler("RCC clk");
    }
}

static void leds_init(void)
{
    GPIO_InitTypeDef g = {0};
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Pin   = LED_GREEN_PIN | LED_RED_PIN;
    HAL_GPIO_Init(GPIOB, &g);
    g.Pin = LED_YELLOW_PIN;
    HAL_GPIO_Init(GPIOE, &g);
}

/* Debounced user button: short press toggles ingest debug, long press
 * (fires while still held) dumps the room table. */
static void button_poll(uint32_t now)
{
    static bool     init, stable, raw_last, long_done;
    static uint32_t raw_since, pressed_at;

    if (!init) {
        GPIO_InitTypeDef g = {0};
        __HAL_RCC_GPIOC_CLK_ENABLE();
        g.Pin  = BTN_PIN;
        g.Mode = GPIO_MODE_INPUT;
        g.Pull = GPIO_NOPULL;            /* resistor on the board pulls it down */
        HAL_GPIO_Init(BTN_PORT, &g);
        init = true;
        raw_last = stable = HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_SET;
        long_done = stable;              /* held at boot: ignore until released */
        raw_since = now;
        return;
    }
    bool raw = HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_SET;
    if (raw != raw_last) {
        raw_last  = raw;
        raw_since = now;
    }
    if (raw != stable && now - raw_since >= BTN_DEBOUNCE_MS) {
        stable = raw;
        if (stable) {                    /* pressed */
            pressed_at = now;
            long_done  = false;
        } else if (!long_done) {         /* released after a short press */
            bool on = !net_server_ingest_debug();
            net_server_set_ingest_debug(on);
            room_state_set_debug(on);
            HAL_GPIO_WritePin(LED_YELLOW_PORT, LED_YELLOW_PIN, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
            log_printf("\r\n[dbg] ===== ingest debug %s (user button; long press = room table) =====\r\n",
                       on ? "ON: printing every ESP packet" : "OFF");
        }
    }
    if (stable && !long_done && now - pressed_at >= DEBUG_LONG_PRESS_MS) {
        long_done = true;
        room_state_debug_dump(now);
    }
}

static void error_handler(const char *what)
{
    __disable_irq();
    (void)what;
    /* Clock setup failed: no reliable UART timing; just blink red forever. */
    __HAL_RCC_GPIOB_CLK_ENABLE();
    GPIO_InitTypeDef g = {.Pin = LED_RED_PIN, .Mode = GPIO_MODE_OUTPUT_PP};
    HAL_GPIO_Init(LED_RED_PORT, &g);
    for (;;) {
        HAL_GPIO_TogglePin(LED_RED_PORT, LED_RED_PIN);
        for (volatile uint32_t i = 0; i < 2000000u; i++) {
        }
    }
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
    log_printf("[assert] %s:%lu\r\n", (const char *)file, (unsigned long)line);
}
#endif
