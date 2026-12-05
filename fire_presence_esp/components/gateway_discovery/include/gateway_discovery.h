#pragma once
/*
 * gateway_discovery (R9): learns the Room Gateway IP from its UDP beacon on
 * GW_DISCOVERY_PORT ("service":"room-gateway", "ip" field, never the packet
 * source). No beacon within GW_DISCOVERY_TIMEOUT_S -> GW_FALLBACK_IP.
 * A beacon always overrides the fallback.
 */
#include "esp_err.h"

typedef enum {
    GW_SRC_NONE = 0,     /* still waiting for the first beacon */
    GW_SRC_BEACON,
    GW_SRC_FALLBACK,
    GW_SRC_RESOLVING,    /* re-resolving after failures; last known IP in use */
} gw_ip_source_t;

#define GW_IP_STR_LEN 16

esp_err_t gateway_discovery_init(void);
/* Copies the IP to use now. ESP_ERR_NOT_FOUND only before the first beacon
 * or fallback is available. Thread-safe and non-blocking. */
esp_err_t gateway_discovery_get_ip(char out[GW_IP_STR_LEN], gw_ip_source_t *source);
/* Called by the uplink after GW_MISSING_REPLIES_RERESOLVE missed replies in a
 * row: forget the beacon IP and resolve again. */
void      gateway_discovery_notify_failure(void);
