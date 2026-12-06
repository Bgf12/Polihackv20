idf_component_register(SRCS "panic_button.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config esp_driver_gpio esp_timer)
