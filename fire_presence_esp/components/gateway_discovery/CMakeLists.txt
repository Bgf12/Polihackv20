idf_component_register(SRCS "gateway_discovery.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config json lwip esp_timer)
