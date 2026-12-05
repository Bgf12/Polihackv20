# camera_vision: camera + esp-dl YOLO11n person count. The task runs on
# core 1; the dual-core esp-dl runtime also uses idle time on core 0.
# Model files come from espressif/coco_detect (see idf_component.yml and
# the CONFIG_COCO_DETECT_* lines in sdkconfig.defaults).
idf_component_register(SRCS "camera_vision.c" "vision_infer.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "."
                       PRIV_REQUIRES app_config esp32-camera coco_detect esp_psram esp_timer)
