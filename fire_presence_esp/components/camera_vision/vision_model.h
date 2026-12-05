#pragma once
/*
 * The ONE file that names the vision model. The model files come from the
 * espressif/coco_detect component (esp-dl); which one is flashed is chosen in
 * sdkconfig.defaults (CONFIG_COCO_DETECT_*). To swap models, change both.
 */
#include "sdkconfig.h"

#if CONFIG_COCO_DETECT_YOLO11N_320_S8_V1
#define VISION_MODEL_FILE         "coco_detect_yolo11n_320_s8_v1.espdl"
#define VISION_MODEL_INPUT        320
#define VISION_MODEL_PSRAM_BYTES  (2 * 1024 * 1024)   /* activation arena, measured at boot */
#else
#define VISION_MODEL_FILE         "coco_detect_yolo11n_s8_v1.espdl"
#define VISION_MODEL_INPUT        640
#define VISION_MODEL_PSRAM_BYTES  (6 * 1024 * 1024)   /* esp-dl README: ~6 MB on ESP32-S3 */
#endif

/* Logged at boot: what the model was trained for (accuracy depends on it) */
#define VISION_MODEL_ASSUMPTIONS  "YOLO11n INT8, COCO 80 classes (person counted), trained on " \
                                  "eye-level/elevated photos: mount the camera high on a wall " \
                                  "facing the room; far, small or hidden people are missed"
