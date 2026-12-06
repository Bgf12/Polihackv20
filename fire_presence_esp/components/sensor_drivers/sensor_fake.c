/* Fake sensor (Stage 3b): constant value, proves the sensor pipeline.
 * Enabled by SENSOR_FAKE_ENABLED in config.h. */
#include "sensor.h"
#include "config.h"

static uint32_t s_reads;

static esp_err_t fake_read(sensor_value_t *out, size_t max, size_t *n)
{
    s_reads++;
    if (SENSOR_FAKE_FAIL_EVERY > 0 && s_reads % SENSOR_FAKE_FAIL_EVERY == 0) {
        *n = 0;
        return ESP_FAIL;              /* simulated failure: no value, never a fake 0 */
    }
    out[0] = (sensor_value_t){ .key = "temp_c", .value = SENSOR_FAKE_VALUE };
    *n = 1;
    return ESP_OK;
}

const sensor_driver_t sensor_fake_driver = {
    .name = "fake",
    .interval_ms = SENSOR_FAKE_INTERVAL_MS,
    .init = NULL,
    .read = fake_read,
};
