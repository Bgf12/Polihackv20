idf_component_register(SRCS "telemetry.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config mesh_net ble_scanner sensor_registry camera_vision hazard panic_button)
