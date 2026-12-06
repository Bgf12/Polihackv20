idf_component_register(SRCS "main.c" "sensor_table.c"
                       INCLUDE_DIRS "."
                       REQUIRES app_config mesh_net ble_scanner sensor_registry sensor_drivers
                                telemetry uplink camera_vision capture_http capture_relay node_watchdog panic_button nvs_flash esp_hw_support esp_psram)
