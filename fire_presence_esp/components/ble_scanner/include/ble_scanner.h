#pragma once
/*
 * ble_scanner: NimBLE passive observer (R2). Counts distinct advertiser
 * addresses seen within BLE_EXPIRY_S. Addresses stay in RAM only and are
 * never exposed outside this component.
 */
#include <stdint.h>
#include "esp_err.h"

esp_err_t ble_scanner_init(void);     /* NimBLE + table; call once */
esp_err_t ble_scanner_start(void);    /* scanning begins once the host syncs */
uint16_t  ble_scanner_get_count(void); /* distinct addresses within the window */
