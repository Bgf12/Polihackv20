idf_component_register(SRCS "capture_relay.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES app_config mesh_net camera_vision esp_hw_support heap)
