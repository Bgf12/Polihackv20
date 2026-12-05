/* DHT11 temperature + humidity (single-wire), reports temp_c and hum_pct.
 * Enabled by SENSOR_DHT11_ENABLED in config.h; pin is SENSOR_DHT11_GPIO.
 *
 * The DHT11 bit timing (26-28 us vs 70 us high pulses) is captured by the
 * RMT RX peripheral, so the CPU never busy-waits and interrupts stay on
 * (a bit-banged read would block core 0 for ~5 ms). Sequence per read:
 *   1. drive the line low for >= 18 ms (vTaskDelay, the sensor task sleeps)
 *   2. arm the RMT receiver, release the line (open drain + pull-up)
 *   3. wait on a queue for the RMT "done" callback (idle line ends the frame)
 *   4. decode the last 40 high pulses, verify the checksum and ranges
 * Any failure returns an error; the registry then omits the values (R8).
 */
#include "sensor.h"
#include "config.h"

#include <string.h>
#include <stdbool.h>
#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "dht11";

#define DHT11_RMT_RES_HZ      1000000   /* 1 tick = 1 us */
#define DHT11_FRAME_BITS      40
#define DHT11_RX_SYMBOLS      64        /* response + 40 bits + end, with margin */

static rmt_channel_handle_t s_rx;
static QueueHandle_t        s_done_q;
static rmt_symbol_word_t    s_symbols[DHT11_RX_SYMBOLS];   /* internal RAM (static) */

static bool dht11_on_recv_done(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t *ed, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)ctx, ed, &woken);
    return woken == pdTRUE;
}

static esp_err_t dht11_init(void)
{
    rmt_rx_channel_config_t ch_cfg = {
        .gpio_num = SENSOR_DHT11_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = DHT11_RMT_RES_HZ,
        .mem_block_symbols = DHT11_RX_SYMBOLS,
    };
    esp_err_t err = rmt_new_rx_channel(&ch_cfg, &s_rx);
    if (err != ESP_OK) return err;

    s_done_q = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    if (!s_done_q) return ESP_ERR_NO_MEM;

    rmt_rx_event_callbacks_t cbs = { .on_recv_done = dht11_on_recv_done };
    err = rmt_rx_register_event_callbacks(s_rx, &cbs, s_done_q);
    if (err == ESP_OK) err = rmt_enable(s_rx);
    if (err != ESP_OK) return err;

    /* Open drain on the same pin: we only ever pull low or let go. The RMT
     * input routing set up above is kept (gpio_config does not touch it). */
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << SENSOR_DHT11_GPIO,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,     /* weak; an external 4.7-10k is still needed */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&io);
    if (err != ESP_OK) return err;
    gpio_set_level(SENSOR_DHT11_GPIO, 1);    /* idle released */

    ESP_LOGI(TAG, "on GPIO%d (RMT RX), interval %d ms", SENSOR_DHT11_GPIO, SENSOR_DHT11_INTERVAL_MS);
    return ESP_OK;
}

/* Flatten RMT symbols into high-pulse widths and decode the last 40. */
static esp_err_t dht11_decode(const rmt_symbol_word_t *sym, size_t n, uint8_t data[5])
{
    uint16_t highs[DHT11_RX_SYMBOLS * 2];
    size_t nh = 0;
    for (size_t i = 0; i < n; i++) {
        if (sym[i].level0 && sym[i].duration0) highs[nh++] = sym[i].duration0;
        if (sym[i].level1 && sym[i].duration1) highs[nh++] = sym[i].duration1;
    }
    /* Only pulses in the data range count; this drops the line-release pulse
     * and the idle tail, and works whether or not the 80 us preamble was seen. */
    size_t nd = 0;
    for (size_t i = 0; i < nh; i++) {
        if (highs[i] >= SENSOR_DHT11_BIT_MIN_US && highs[i] <= SENSOR_DHT11_BIT_MAX_US) highs[nd++] = highs[i];
    }
    if (nd < DHT11_FRAME_BITS) return ESP_ERR_INVALID_SIZE;

    memset(data, 0, 5);
    const uint16_t *bits = &highs[nd - DHT11_FRAME_BITS];
    for (int b = 0; b < DHT11_FRAME_BITS; b++) {
        data[b / 8] = (uint8_t)((data[b / 8] << 1) | (bits[b] > SENSOR_DHT11_ONE_THRESH_US));
    }
    if ((uint8_t)(data[0] + data[1] + data[2] + data[3]) != data[4]) return ESP_ERR_INVALID_CRC;
    if ((data[0] | data[1] | data[2] | data[3]) == 0) return ESP_ERR_INVALID_RESPONSE;  /* all-zero frame */
    return ESP_OK;
}

static esp_err_t dht11_read(sensor_value_t *out, size_t max, size_t *n)
{
    *n = 0;
    if (max < 2) return ESP_ERR_INVALID_SIZE;
    if (esp_timer_get_time() / 1000 < SENSOR_DHT11_POWERUP_MS) return ESP_ERR_INVALID_STATE;

    xQueueReset(s_done_q);

    /* start signal: >= 18 ms low; +1 tick so the delay is never short */
    gpio_set_level(SENSOR_DHT11_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(SENSOR_DHT11_START_LOW_MS) + 1);

    rmt_receive_config_t rx_cfg = {
        .signal_range_min_ns = SENSOR_DHT11_GLITCH_NS,
        .signal_range_max_ns = SENSOR_DHT11_IDLE_US * 1000,
    };
    esp_err_t err = rmt_receive(s_rx, s_symbols, sizeof(s_symbols), &rx_cfg);
    gpio_set_level(SENSOR_DHT11_GPIO, 1);    /* release: sensor answers in 20-40 us */
    if (err != ESP_OK) return err;

    rmt_rx_done_event_data_t ev;
    if (xQueueReceive(s_done_q, &ev, pdMS_TO_TICKS(SENSOR_DHT11_TIMEOUT_MS)) != pdTRUE) {
        /* no edge at all (sensor absent): abort the pending receive */
        rmt_disable(s_rx);
        rmt_enable(s_rx);
        return ESP_ERR_TIMEOUT;
    }

    uint8_t d[5];
    err = dht11_decode(ev.received_symbols, ev.num_symbols, d);
    if (err != ESP_OK) return err;

    float hum = d[0] + d[1] * 0.1f;
    float temp = d[2] + (d[3] & 0x7F) * 0.1f;
    if (d[3] & 0x80) temp = -temp;           /* newer DHT11 revisions flag sub-zero here */
    if (hum > 100.0f || temp < SENSOR_DHT11_TEMP_MIN_C || temp > SENSOR_DHT11_TEMP_MAX_C) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    out[0] = (sensor_value_t){ .key = "temp_c",  .value = temp };
    out[1] = (sensor_value_t){ .key = "hum_pct", .value = hum };
    *n = 2;
    return ESP_OK;
}

const sensor_driver_t sensor_dht11_driver = {
    .name = "dht11",
    .interval_ms = SENSOR_DHT11_INTERVAL_MS,
    .init = dht11_init,
    .read = dht11_read,
};
