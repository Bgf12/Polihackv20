idf_component_register(SRCS "ble_scanner.c" "ble_filter.c" "ble_classify.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config bt esp_timer esp_psram heap)
