#include "panic_button.h"
#include "config.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "panic";

#if PANIC_ENABLED
static esp_timer_handle_t s_timer;
static panic_button_cb_t  s_cb;
static volatile int64_t   s_until_us;    /* active while now < this */
static volatile bool      s_active_logged;
static int  s_low_samples;
static bool s_pressed;

/* Polled, not an interrupt: needs no ISR in IRAM, debounces for free, and a
 * 20 ms timer costs next to nothing. Runs in the esp_timer task (core 0). */
static void poll(void *arg)
{
    bool low = gpio_get_level(PANIC_GPIO) == 0;
    s_low_samples = low ? (s_low_samples < PANIC_DEBOUNCE_SAMPLES ? s_low_samples + 1 : s_low_samples) : 0;

    if (!s_pressed && s_low_samples >= PANIC_DEBOUNCE_SAMPLES) {
        s_pressed = true;
        s_until_us = esp_timer_get_time() + (int64_t)PANIC_HOLD_S * 1000000;
        s_active_logged = true;
        ESP_LOGW(TAG, "button pressed: hazard %s for %d s", PANIC_HAZARD_NAME, PANIC_HOLD_S);
        if (s_cb) s_cb();
    } else if (s_pressed && !low) {
        s_pressed = false;   /* released: the next press counts again */
    }
    if (s_active_logged && esp_timer_get_time() >= s_until_us) {
        s_active_logged = false;
        ESP_LOGW(TAG, "%s over, back to the normal hazard rules", PANIC_HAZARD_NAME);
    }
}
#endif

esp_err_t panic_button_init(panic_button_cb_t on_press)
{
#if !PANIC_ENABLED
    (void)on_press;
    return ESP_ERR_NOT_SUPPORTED;
#else
    s_cb = on_press;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PANIC_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,     /* button pulls the pin to GND */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;

    /* a button already held (or shorted) at boot is not a press */
    s_pressed = gpio_get_level(PANIC_GPIO) == 0;
    if (s_pressed) ESP_LOGW(TAG, "GPIO%d is low at boot: release the button to arm it", PANIC_GPIO);

    const esp_timer_create_args_t a = { .callback = poll, .name = "panic" };
    err = esp_timer_create(&a, &s_timer);
    if (err == ESP_OK) err = esp_timer_start_periodic(s_timer, PANIC_POLL_MS * 1000);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "button on GPIO%d (pull-up, press = low): %s for %d s",
                 PANIC_GPIO, PANIC_HAZARD_NAME, PANIC_HOLD_S);
    }
    return err;
#endif
}

bool panic_button_active(void)
{
#if PANIC_ENABLED
    return esp_timer_get_time() < s_until_us;
#else
    return false;
#endif
}
