/*
 * Sensor registry entries. Adding a sensor:
 *   1. one driver file in components/sensor_drivers/
 *   2. one entry below (extern + table line)
 *   3. one SENSOR_<NAME>_ENABLED switch in config.h
 */
#include "config.h"
#include "sensor_registry.h"
#include "sensor_table.h"

#if SENSOR_FAKE_ENABLED
extern const sensor_driver_t sensor_fake_driver;
#endif
#if SENSOR_DHT11_ENABLED
extern const sensor_driver_t sensor_dht11_driver;
#endif
#if SENSOR_GAS_ENABLED
extern const sensor_driver_t sensor_gas_driver;
#endif

static const sensor_driver_t *const s_table[] = {
#if SENSOR_FAKE_ENABLED
    &sensor_fake_driver,
#endif
#if SENSOR_DHT11_ENABLED
    &sensor_dht11_driver,
#endif
#if SENSOR_GAS_ENABLED
    &sensor_gas_driver,
#endif
    NULL,   /* keeps the array non-empty when no sensor is enabled */
};

void sensor_table_register_all(void)
{
    for (size_t i = 0; s_table[i]; i++) {
        sensor_registry_register(s_table[i]);
    }
}
