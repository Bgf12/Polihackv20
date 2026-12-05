# camera_vision: camera + Edge Impulse FOMO + tracker on core 1.
# The Edge Impulse export lives in ./ei_model/ and is compiled by ./ei_lib/.
# Without ei_model/ the wrapper builds a stub and vision reports unhealthy.
idf_component_register(SRCS "camera_vision.c" "vision_infer.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "."
                       PRIV_REQUIRES app_config centroid_tracker ei_lib espressif__pedestrian_detect
                                     esp32-camera esp_psram esp_timer)

# vision_infer.cpp instantiates SDK inline code: it needs the same aliasing
# rule, and GCC 14 -O2 reports a false "used uninitialized" in numpy.hpp log().
target_compile_options(${COMPONENT_LIB} PRIVATE
    -fno-strict-aliasing -Wno-uninitialized -Wno-maybe-uninitialized)
