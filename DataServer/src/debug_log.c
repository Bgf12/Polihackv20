/**
 * @file    debug_log.c
 * @brief   Non-blocking ring-buffered logging on USART3 (PD8 TX / PD9 RX, AF7),
 *          which the NUCLEO-H753ZI routes to the ST-LINK virtual COM port.
 */
#include "debug_log.h"
#include "app_config.h"
#include "stm32h7xx_hal.h"

#include <stdarg.h>
#include <stdio.h>

#ifndef LOG_RING_SIZE
#define LOG_RING_SIZE 16384u /* power of two; room for debug-button packet dumps */
#endif

static UART_HandleTypeDef s_uart;
static char              s_ring[LOG_RING_SIZE] __attribute__((section(".dtcm_bss")));
static volatile uint32_t s_head; /* write index (producer: main loop) */
static volatile uint32_t s_tail; /* read index  (consumer: debug_log_poll) */
static uint32_t          s_dropped;

void debug_log_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_USART3_CLK_ENABLE();

    gpio.Pin       = GPIO_PIN_8 | GPIO_PIN_9;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF7_USART3;
    HAL_GPIO_Init(GPIOD, &gpio);

    s_uart.Instance            = USART3;
    s_uart.Init.BaudRate       = DEBUG_UART_BAUD;
    s_uart.Init.WordLength     = UART_WORDLENGTH_8B;
    s_uart.Init.StopBits       = UART_STOPBITS_1;
    s_uart.Init.Parity         = UART_PARITY_NONE;
    s_uart.Init.Mode           = UART_MODE_TX_RX;
    s_uart.Init.HwFlowCtl      = UART_HWCONTROL_NONE;
    s_uart.Init.OverSampling   = UART_OVERSAMPLING_16;
    s_uart.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    s_uart.Init.ClockPrescaler = UART_PRESCALER_DIV1;
    (void)HAL_UART_Init(&s_uart);
    (void)HAL_UARTEx_EnableFifoMode(&s_uart); /* 16-byte TX FIFO */
}

void log_write(const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint32_t next = (s_head + 1u) & (LOG_RING_SIZE - 1u);
        if (next == s_tail) {          /* full: drop the rest, never block */
            s_dropped += (uint32_t)(len - i);
            return;
        }
        s_ring[s_head] = data[i];
        s_head = next;
    }
}

void log_printf(const char *fmt, ...)
{
    char    line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof line) {
        n = (int)sizeof line - 1;
    }
    log_write(line, (size_t)n);
}

void debug_log_poll(void)
{
    USART_TypeDef *u = s_uart.Instance;
    /* Push bytes while the TX FIFO has room; never wait. */
    while (s_tail != s_head && (u->ISR & USART_ISR_TXE_TXFNF) != 0u) {
        u->TDR = (uint8_t)s_ring[s_tail];
        s_tail = (s_tail + 1u) & (LOG_RING_SIZE - 1u);
    }
}

void debug_log_flush_blocking(uint32_t timeout_ms)
{
    uint32_t t0 = HAL_GetTick();
    while (s_tail != s_head && (HAL_GetTick() - t0) < timeout_ms) {
        debug_log_poll();
    }
}

uint32_t debug_log_dropped(void)
{
    return s_dropped;
}

/* newlib syscall: route printf()/puts() (incl. LwIP diagnostics) to the ring. */
int _write(int fd, const char *buf, int len)
{
    (void)fd;
    if (len > 0) {
        log_write(buf, (size_t)len);
    }
    return len;
}
