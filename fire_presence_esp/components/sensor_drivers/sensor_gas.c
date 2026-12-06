/* Gas sensor, reports gas_mv (calibrated ADC voltage in millivolts).
 * Enabled by SENSOR_GAS_ENABLED in config.h; pin is SENSOR_GAS_GPIO.
 *
 * Placeholder hardware: a potentiometer between 3V3 and GND, wiper on D9.
 * A real analog gas sensor (e.g. MQ-2 module, AOUT) replaces it unchanged
 * as long as its output stays inside the ADC range (~0-3.1 V at 12 dB;
 * use a divider for 5 V modules). Converting mV to ppm is sensor-specific
 * and would live here. Hazard thresholds are NOT here: see the hazard
 * component and HAZARD_* in config.h.
 */
#include "sensor.h"
#include "config.h"

#include <stdbool.h>
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

static const char *TAG = "gas";

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t         s_cali;
static adc_channel_t             s_chan;

static esp_err_t gas_init(void)
{
    adc_unit_t unit;
    esp_err_t err = adc_oneshot_io_to_channel(SENSOR_GAS_GPIO, &unit, &s_chan);
    if (err != ESP_OK) return err;
    if (unit != ADC_UNIT_1) {   /* ADC2 is unusable while Wi-Fi is on */
        ESP_LOGE(TAG, "GPIO%d is not an ADC1 pin", SENSOR_GAS_GPIO);
        return ESP_ERR_INVALID_ARG;
    }
    adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = unit, .ulp_mode = ADC_ULP_MODE_DISABLE };
    err = adc_oneshot_new_unit(&ucfg, &s_adc);
    if (err != ESP_OK) return err;
    adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    err = adc_oneshot_config_channel(s_adc, s_chan, &ccfg);
    if (err != ESP_OK) return err;

    /* factory eFuse calibration -> real millivolts. Without it a raw
     * reading has no trustworthy unit, so the sensor stays off (no guess). */
    adc_cali_curve_fitting_config_t cal = {
        .unit_id = unit, .chan = s_chan, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_cali_create_scheme_curve_fitting(&cal, &s_cali);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no ADC calibration (%s): gas sensor off", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "on GPIO%d (ADC1 ch%d, 12 dB), %d samples per read, interval %d ms",
             SENSOR_GAS_GPIO, (int)s_chan, SENSOR_GAS_SAMPLES, SENSOR_GAS_INTERVAL_MS);
    return ESP_OK;
}

static esp_err_t gas_read(sensor_value_t *out, size_t max, size_t *n)
{
    *n = 0;
    if (max < 1) return ESP_ERR_INVALID_SIZE;
    int sum_mv = 0;
    for (int i = 0; i < SENSOR_GAS_SAMPLES; i++) {   /* each conversion takes microseconds */
        int raw, mv;
        esp_err_t err = adc_oneshot_read(s_adc, s_chan, &raw);
        if (err == ESP_OK) err = adc_cali_raw_to_voltage(s_cali, raw, &mv);
        if (err != ESP_OK) return err;
        sum_mv += mv;
    }
    out[0] = (sensor_value_t){ .key = "gas_mv", .value = (float)sum_mv / SENSOR_GAS_SAMPLES };
    *n = 1;
    return ESP_OK;
}

const sensor_driver_t sensor_gas_driver = {
    .name = "gas",
    .interval_ms = SENSOR_GAS_INTERVAL_MS,
    .init = gas_init,
    .read = gas_read,
};
