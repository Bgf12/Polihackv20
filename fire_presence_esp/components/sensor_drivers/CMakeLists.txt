# One .c file per sensor driver; new files are picked up automatically.
file(GLOB driver_srcs "${CMAKE_CURRENT_LIST_DIR}/*.c")
idf_component_register(SRCS ${driver_srcs}
                       PRIV_REQUIRES app_config sensor_registry esp_driver_gpio esp_driver_rmt)
