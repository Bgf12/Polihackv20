idf_component_register(SRCS "capture_http.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config camera_vision capture_relay mesh_net esp_http_server lwip)
