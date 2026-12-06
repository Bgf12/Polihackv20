#pragma once
/*
 * panic_button: a push button on PANIC_GPIO (XIAO D8) to GND, internal
 * pull-up. A press makes the node send the hazard PANIC_HAZARD_NAME for
 * PANIC_HOLD_S seconds; a new press restarts that time.
 */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef void (*panic_button_cb_t)(void);

/* on_press runs in the esp_timer task on every new press (keep it short,
 * e.g. wake the report task). Returns ESP_ERR_NOT_SUPPORTED if disabled. */
esp_err_t panic_button_init(panic_button_cb_t on_press);

/* true for PANIC_HOLD_S after the latest press */
bool      panic_button_active(void);
