#pragma once
/*
 * ble_scanner: NimBLE passive observer (R2) with the personal-device filter
 * (R19). Addresses stay in RAM only and are never exposed outside this
 * component; only counts leave it.
 */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint16_t counted;     /* = ble_count: what the BLE_COUNT_* switches allow */
    uint16_t personal;    /* phones, watches, tablets (rules) */
    uint16_t computer;    /* laptops, desktops (rules) */
    uint16_t accessory;   /* earbuds, headsets, mice (rules) */
    uint16_t tag;         /* AirTag, Tile, SmartTag (rules) */
    uint16_t fixture;     /* TVs, beacons, thermostats ... (rules) */
    uint16_t unknown;     /* not identified, not learned as a fixture */
    uint16_t learned;     /* not identified, learned as a room fixture */
    uint16_t total;       /* all devices above the RSSI cutoff in the TTL window */
    uint16_t learned_addrs, learned_fps;   /* size of the learned-fixture memory */
    bool     learning;    /* camera learning active right now (room empty long enough) */
} ble_scanner_stats_t;

esp_err_t ble_scanner_init(void);      /* NimBLE + table; call once */
esp_err_t ble_scanner_start(void);     /* scanning begins once the host syncs */
uint16_t  ble_scanner_get_count(void); /* filtered count (= stats.counted) */
void      ble_scanner_get_stats(ble_scanner_stats_t *out);
/* Wiring from the camera: true while vision is healthy and sees 0 people. */
void      ble_scanner_set_room_empty(bool empty);
