idf_component_register(SRCS "main.c" "sensor_table.c"
                       INCLUDE_DIRS "."
                       REQUIRES app_config mesh_net ble_scanner sensor_registry sensor_drivers
                                telemetry uplink gateway_discovery debug_http camera_vision nvs_flash esp_hw_support esp_psram)
