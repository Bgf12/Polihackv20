/* DHT11 temperature + humidity on one data pin (SENSOR_DHT11_GPIO).
 * The start pulse is driven with the GPIO (open drain, idle high); the reply
 * (40 bits, ~4 ms of 26/70 us pulses) is timed by the RMT peripheral, so no
 * interrupts are disabled and no busy-wait runs on the Wi-Fi core. */
#include "sensor.h"
#include "config.h"

#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "dht11";

#define DHT_RMT_RES_HZ      1000000   /* 1 tick = 1 us */
#define DHT_RMT_SYMBOLS     64
#define DHT_BITS            40
#define DHT_BIT1_MIN_US     48        /* high pulse: ~26 us = 0, ~70 us = 1 */
#define DHT_GLITCH_NS       3000
#define DHT_IDLE_NS         200000    /* line high this long = reply finished */
#define DHT_START_LOW_MS    20        /* host start pulse, >= 18 ms */
#define DHT_REPLY_TIMEOUT_MS 50

static rmt_channel_handle_t s_rx;
static QueueHandle_t        s_done;
static rmt_symbol_word_t    s_sym[DHT_RMT_SYMBOLS];

static bool IRAM_ATTR on_rx_done(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t *ev, void *arg)
{
    BaseType_t woken = pdFALSE;
    size_t n = ev->num_symbols;
    xQueueSendFromISR(s_done, &n, &woken);
    return woken == pdTRUE;
}

static esp_err_t dht11_init(void)
{
    s_done = xQueueCreate(1, sizeof(size_t));
    if (!s_done) return ESP_ERR_NO_MEM;
    const rmt_rx_channel_config_t cfg = {
        .gpio_num = SENSOR_DHT11_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = DHT_RMT_RES_HZ,
        .mem_block_symbols = DHT_RMT_SYMBOLS,
    };
    esp_err_t err = rmt_new_rx_channel(&cfg, &s_rx);
    if (err != ESP_OK) return err;
    const rmt_rx_event_callbacks_t cbs = { .on_recv_done = on_rx_done };
    if ((err = rmt_rx_register_event_callbacks(s_rx, &cbs, NULL)) != ESP_OK) return err;
    if ((err = rmt_enable(s_rx)) != ESP_OK) return err;
    /* same pin also drives the start pulse: open drain + pull-up, idle high */
    gpio_set_direction(SENSOR_DHT11_GPIO, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_pull_mode(SENSOR_DHT11_GPIO, GPIO_PULLUP_ONLY);
    gpio_set_level(SENSOR_DHT11_GPIO, 1);
    ESP_LOGI(TAG, "init on GPIO%d (XIAO D10), every %d ms", SENSOR_DHT11_GPIO, SENSOR_DHT11_INTERVAL_MS);
    return ESP_OK;
}

static esp_err_t dht11_read(sensor_value_t *out, size_t max, size_t *n)
{
    *n = 0;
    if (!s_rx || max < 2) return ESP_ERR_INVALID_STATE;

    gpio_set_level(SENSOR_DHT11_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(DHT_START_LOW_MS));
    xQueueReset(s_done);
    const rmt_receive_config_t rc = { .signal_range_min_ns = DHT_GLITCH_NS, .signal_range_max_ns = DHT_IDLE_NS };
    esp_err_t err = rmt_receive(s_rx, s_sym, sizeof(s_sym), &rc);
    gpio_set_level(SENSOR_DHT11_GPIO, 1);              /* release: sensor replies */
    if (err != ESP_OK) return err;

    size_t nsym = 0;
    if (xQueueReceive(s_done, &nsym, pdMS_TO_TICKS(DHT_REPLY_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGD(TAG, "no reply");
        return ESP_ERR_TIMEOUT;
    }

    /* collect high-pulse widths in order; the last 40 are the data bits */
    uint16_t highs[2 * DHT_RMT_SYMBOLS];
    size_t nh = 0;
    for (size_t i = 0; i < nsym; i++) {
        if (s_sym[i].level0 && s_sym[i].duration0) highs[nh++] = s_sym[i].duration0;
        if (s_sym[i].level1 && s_sym[i].duration1) highs[nh++] = s_sym[i].duration1;
    }
    if (nh < DHT_BITS) {
        ESP_LOGD(TAG, "short reply: %u high pulses", (unsigned)nh);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t b[5] = {0};
    for (int i = 0; i < DHT_BITS; i++) {
        if (highs[nh - DHT_BITS + i] > DHT_BIT1_MIN_US) b[i / 8] |= (uint8_t)(0x80 >> (i % 8));
    }
    if ((uint8_t)(b[0] + b[1] + b[2] + b[3]) != b[4]) {
        ESP_LOGD(TAG, "checksum mismatch");
        return ESP_ERR_INVALID_CRC;
    }
    float hum = b[0] + b[1] * 0.1f;
    float temp = (b[2] & 0x7f) + (b[3] & 0x7f) * 0.1f;   /* bit 7 of byte 3: below 0 C */
    if (b[3] & 0x80) temp = -temp;
    if (hum > 100.0f) return ESP_ERR_INVALID_RESPONSE;

    out[0] = (sensor_value_t){ .key = "temp_c", .value = temp };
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
