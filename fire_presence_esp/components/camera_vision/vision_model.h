#pragma once
/*
 * The ONE file that names the Edge Impulse model. To swap models, replace
 * components/camera_vision/ei_model/ with the new export and edit this file.
 * Input size comes from the model itself (EI_CLASSIFIER_INPUT_WIDTH/HEIGHT);
 * the 96x96 camera frame is downscaled to it and centroids are scaled back.
 */

#define VISION_MODEL_PROJECT_NAME  "esp32-cam-object-detection (EI project 241127)"

/* Entry header of the exported library (relative to ei_model/) */
#define VISION_MODEL_HEADER        "edge-impulse-sdk/classifier/ei_run_classifier.h"

/* Logged at boot: what the model was trained for (accuracy depends on it) */
#define VISION_MODEL_ASSUMPTIONS   "FOMO int8, 48x48 grayscale, 1 label \"Human\"; trained for " \
                                   "an ESP32-CAM view of whole people, NOT an overhead view of heads: " \
                                   "expect poor doorway accuracy until retrained on overhead images"

#if defined(__has_include)
#if __has_include(VISION_MODEL_HEADER)
#define VISION_MODEL_AVAILABLE 1
#endif
#endif
#ifndef VISION_MODEL_AVAILABLE
#define VISION_MODEL_AVAILABLE 0
#endif
