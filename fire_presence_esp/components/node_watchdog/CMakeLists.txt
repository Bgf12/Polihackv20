idf_component_register(SRCS "node_watchdog.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config mesh_net esp_system esp_timer)
