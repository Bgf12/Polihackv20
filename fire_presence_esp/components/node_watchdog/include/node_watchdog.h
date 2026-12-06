#pragma once
/*
 * node_watchdog (R21): two layers that bring a node back by restarting it.
 *  1. Hang: the ESP-IDF task watchdog (CONFIG_ESP_TASK_WDT_PANIC) resets
 *     the chip when a subscribed task stops running for
 *     CONFIG_ESP_TASK_WDT_TIMEOUT_S, or an idle task is starved.
 *  2. No data: if this node has sent no data for the current limit
 *     (NODE_WD_NO_SEND_S, doubled after every consecutive watchdog
 *     restart up to NODE_WD_BACKOFF_MAX_S), it logs why and restarts.
 *     "Data sent" = a report accepted by the mesh parent (node) or a
 *     datagram sent to the gateway (root); the caller decides and calls
 *     node_watchdog_data_sent().
 * All calls except init come from ONE task (the report task) or, for
 * subscribe/feed, from each task that wants hang protection.
 */
#include <stdbool.h>

/* Early in app_main: logs why the previous run ended (crash, watchdog, ...). */
void node_watchdog_init(void);
/* The calling task joins the task watchdog; it must then call feed(). */
void node_watchdog_subscribe(void);
void node_watchdog_feed(void);
/* Data left this node (also called on a root role change: a new start). */
void node_watchdog_data_sent(void);
/* Restarts the chip if the no-data limit is exceeded. Report task only. */
void node_watchdog_check(void);
