#pragma once
/*
 * The ONE file that selects and names the vision model. Swapping models
 * touches only this file and the model files themselves.
 *
 * Backends:
 *   VISION_BACKEND_EI    Edge Impulse FOMO from ei_model/ (grayscale camera)
 *   VISION_BACKEND_ESPDL ESP-DL pedestrian_detect (PicoDet, RGB565 camera)
 * Detections always reach the tracker in VISION_IMG_W x VISION_IMG_H (96x96)
 * coordinates, so the line/tracker tunables in config.h do not change.
 */
#define VISION_BACKEND_EI     1
#define VISION_BACKEND_ESPDL  2
#define VISION_BACKEND        VISION_BACKEND_ESPDL

#if VISION_BACKEND == VISION_BACKEND_ESPDL

#define VISION_MODEL_PROJECT_NAME  "esp-dl pedestrian_detect pico_s8_v1"
#define VISION_MODEL_ASSUMPTIONS   "PicoDet int8, 224x224 RGB, whole pedestrians (side/oblique views), " \
                                   "score threshold from VISION_MIN_CONFIDENCE; NOT trained on overhead heads; ~125 ms/frame on S3"
/* camera capture for this backend (esp32-camera enums) */
#define VISION_CAM_PIXFORMAT       PIXFORMAT_RGB565    /* OV2640: big-endian RGB565 */
#define VISION_CAM_FRAMESIZE       FRAMESIZE_240X240   /* model resizes to 224x224 */
#define VISION_MODEL_AVAILABLE     1

#else  /* VISION_BACKEND_EI */

#define VISION_MODEL_PROJECT_NAME  "esp32-cam-object-detection (EI project 241127)"
#define VISION_MODEL_HEADER        "edge-impulse-sdk/classifier/ei_run_classifier.h"
#define VISION_MODEL_ASSUMPTIONS   "FOMO int8, 48x48 grayscale, 1 label \"Human\"; trained for " \
                                   "an ESP32-CAM view of whole people, NOT an overhead view of heads: " \
                                   "expect poor doorway accuracy until retrained on overhead images"
#define VISION_CAM_PIXFORMAT       PIXFORMAT_GRAYSCALE
#define VISION_CAM_FRAMESIZE       FRAMESIZE_96X96

#if defined(__has_include)
#if __has_include(VISION_MODEL_HEADER)
#define VISION_MODEL_AVAILABLE 1
#endif
#endif
#ifndef VISION_MODEL_AVAILABLE
#define VISION_MODEL_AVAILABLE 0
#endif

#endif
