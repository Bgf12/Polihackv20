#pragma once
/*
 * The ONE file that names the Edge Impulse model. To swap models, copy the
 * new export into components/camera_vision/ei_model/ and edit this file.
 */

/* Placeholder: set to your Edge Impulse project name */
#define VISION_MODEL_PROJECT_NAME  "CHANGE_ME_ei_project"

/* Entry header of the exported C++ library (relative to ei_model/) */
#define VISION_MODEL_HEADER        "edge-impulse-sdk/classifier/ei_run_classifier.h"

/* Logged at boot: what the model was trained for (accuracy depends on it) */
#define VISION_MODEL_ASSUMPTIONS   "FOMO 96x96 grayscale, overhead view of heads, " \
                                   "camera height ~2.5 m, indoor lighting (PLACEHOLDER)"

#if defined(__has_include)
#if __has_include(VISION_MODEL_HEADER)
#define VISION_MODEL_AVAILABLE 1
#endif
#endif
#ifndef VISION_MODEL_AVAILABLE
#define VISION_MODEL_AVAILABLE 0
#endif
