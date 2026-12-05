/**
 * @file    debug_log.h
 * @brief   Non-blocking debug logging over USART3 (ST-LINK virtual COM port).
 *
 * log_printf() formats into a static ring buffer and returns immediately;
 * debug_log_poll() (called from the main loop) feeds the UART TX FIFO without
 * ever waiting. If the ring is full, excess characters are dropped and counted
 * rather than stalling the network stack.
 *
 * printf() is also routed here (newlib _write), so LwIP diagnostics work too.
 */
#ifndef DEBUG_LOG_H
#define DEBUG_LOG_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void     debug_log_init(void);
void     debug_log_poll(void);
void     debug_log_flush_blocking(uint32_t timeout_ms);  /* for fault paths only */
void     log_write(const char *data, size_t len);
void     log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint32_t debug_log_dropped(void);

#ifdef __cplusplus
}
#endif

#endif /* DEBUG_LOG_H */
