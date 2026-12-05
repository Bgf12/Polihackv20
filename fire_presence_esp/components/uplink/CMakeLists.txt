idf_component_register(SRCS "uplink.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config gateway_discovery json lwip esp_timer)
