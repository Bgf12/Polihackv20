#pragma once
/*
 * ble_classify (R19 layer 1): sorts one BLE advertisement into a device
 * category from its content, and makes a fingerprint of its layout for
 * learning. Pure logic: no ESP-IDF includes, host-testable. Private to
 * the ble_scanner component.
 */
#include <stdbool.h>
#include <stdint.h>

/* Numeric order = precedence: when one address sends several kinds of
 * advertisement, the highest category seen wins. */
typedef enum {
    BLE_CAT_UNKNOWN = 0,
    BLE_CAT_TAG,         /* AirTag / Find My, Tile, SmartTag */
    BLE_CAT_ACCESSORY,   /* earbuds, headsets, mice, keyboards */
    BLE_CAT_FIXTURE,     /* TVs, beacons, thermostats, lights, HomeKit ... */
    BLE_CAT_COMPUTER,    /* laptops, desktops */
    BLE_CAT_PERSONAL,    /* phones, watches, tablets, glasses */
    BLE_CAT_COUNT
} ble_cat_t;

typedef enum {
    BLE_ADDR_KIND_PUBLIC = 0,   /* fixed */
    BLE_ADDR_KIND_STATIC,       /* random static: fixed until power cycle */
    BLE_ADDR_KIND_RPA,          /* resolvable private: rotates (phones, watches) */
    BLE_ADDR_KIND_NRPA,         /* non-resolvable private: rotates */
} ble_addr_kind_t;

/* addr_type: 0 public, 1 random (NimBLE ble_addr_t.type; 2/3 = resolved ids).
 * addr: 6 bytes, least significant first (NimBLE order). */
ble_addr_kind_t ble_addr_kind(uint8_t addr_type, const uint8_t addr[6]);
static inline bool ble_addr_kind_fixed(ble_addr_kind_t k)
{
    return k == BLE_ADDR_KIND_PUBLIC || k == BLE_ADDR_KIND_STATIC;
}

typedef struct {
    ble_cat_t cat;
    uint32_t  fingerprint;   /* layout of the advertisement, stable across
                                address rotation; never 0 */
} ble_class_t;

void ble_classify(ble_addr_kind_t kind, uint8_t event_type,
                  const uint8_t *adv, uint8_t len, ble_class_t *out);

const char *ble_cat_name(ble_cat_t c);
