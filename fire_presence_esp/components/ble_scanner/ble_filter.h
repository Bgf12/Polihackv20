#pragma once
/*
 * ble_filter (R19): the device table plus the learning layer. Pure logic
 * (time is passed in, no locking, no ESP-IDF), host-testable. ble_scanner.c
 * owns one instance, allocates it (PSRAM) and serialises all calls.
 */
#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "ble_classify.h"
#include "ble_scanner.h"

typedef struct {
    uint8_t  addr[6];        /* RAM only, never leaves this component */
    uint8_t  addr_type;
    uint8_t  used;
    uint8_t  cat;            /* ble_cat_t, highest seen while present */
    uint8_t  kind;           /* ble_addr_kind_t */
    uint8_t  learned;        /* unknown device recognised as a fixture */
    uint8_t  pad;
    uint32_t first_ms;       /* start of continuous presence */
    uint32_t last_ms;
    uint32_t fp;             /* latest advertisement fingerprint */
    int16_t  rssi_avg_x16;   /* running mean, 1/16 dB */
    uint16_t rssi_dev_x16;   /* running mean absolute deviation, 1/16 dB */
} ble_dev_t;

typedef struct {
    uint8_t  addr[6];
    uint8_t  addr_type;
    uint8_t  used;
    uint32_t last_ms;
} ble_learned_addr_t;

typedef struct {
    uint32_t fp;             /* 0 = free */
    uint32_t last_ms;
} ble_learned_fp_t;

typedef struct {
    ble_dev_t          dev[BLE_TABLE_SIZE];
    ble_learned_addr_t addrs[BLE_LEARNED_MAX];
    ble_learned_fp_t   fps[BLE_LEARNED_MAX];
    bool               empty;          /* camera reports 0 people */
    uint32_t           empty_since_ms;
    uint32_t           evictions;
    uint32_t           learned_camera, learned_stationary;   /* totals, for logs */
} ble_filter_t;

void ble_filter_init(ble_filter_t *f);
/* One advertisement above the RSSI cutoff. Returns true if a device had
 * to be evicted because the table was full. */
bool ble_filter_seen(ble_filter_t *f, uint8_t addr_type, const uint8_t addr[6], uint8_t event_type,
                     const uint8_t *adv, uint8_t len, int8_t rssi, uint32_t now_ms);
/* Camera state: true while the room is known to be empty (vision healthy, 0 people). */
void ble_filter_set_room_empty(ble_filter_t *f, bool empty, uint32_t now_ms);
/* Counts over devices heard in the last BLE_EXPIRY_S; also forgets old fixtures. */
void ble_filter_stats(ble_filter_t *f, uint32_t now_ms, ble_scanner_stats_t *out);
