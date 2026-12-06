idf_component_register(SRCS "uplink.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config json lwip esp_timer esp_system)
