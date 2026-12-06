# One .c file per sensor driver, picked up by the glob. The glob runs only at
# CMake configure time: after adding a driver file run `pio run -t clean` once.
file(GLOB driver_srcs "${CMAKE_CURRENT_LIST_DIR}/*.c")
idf_component_register(SRCS ${driver_srcs}
                       # common peripheral drivers, listed once so a new driver stays "one file"
                       PRIV_REQUIRES app_config sensor_registry
                                     esp_driver_gpio esp_driver_rmt esp_adc esp_timer)
