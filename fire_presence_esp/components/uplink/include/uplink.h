#pragma once
/*
 * uplink: root only. Takes node reports (already in the gateway room format,
 * v6), validates and normalises them, batches them into JSON arrays and sends
 * them over UDP to the gateway.
 * Never blocks the caller.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t uplink_init(void);
/* true while this node is root AND has an IP; false tears the socket down */
void      uplink_set_active(bool active);
/* Queue one contract A message (copied). Drops silently if inactive/full. */
esp_err_t uplink_submit(const uint8_t *data, size_t len);
/* Datagrams handed to the network so far (liveness watchdog on the root). */
uint32_t  uplink_datagrams_sent(void);
