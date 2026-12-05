# camera_vision: camera + Edge Impulse FOMO + tracker on core 1.
# The Edge Impulse C++ library export goes into ./ei_model/ (folder with
# edge-impulse-sdk/, model-parameters/, tflite-model/). Without it the
# component builds a stub and vision reports itself unhealthy.
set(srcs "camera_vision.c" "vision_infer.cpp")
set(priv_incs ".")
set(EI_DIR "${CMAKE_CURRENT_LIST_DIR}/ei_model")

if(EXISTS "${EI_DIR}/edge-impulse-sdk")
    file(GLOB_RECURSE ei_srcs
        "${EI_DIR}/tflite-model/*.cpp"
        "${EI_DIR}/edge-impulse-sdk/dsp/*.c" "${EI_DIR}/edge-impulse-sdk/dsp/*.cpp"
        "${EI_DIR}/edge-impulse-sdk/porting/espressif/*.c"
        "${EI_DIR}/edge-impulse-sdk/porting/espressif/*.cpp"
        "${EI_DIR}/edge-impulse-sdk/porting/espressif/*.S"
        "${EI_DIR}/edge-impulse-sdk/tensorflow/lite/*.c"
        "${EI_DIR}/edge-impulse-sdk/tensorflow/lite/*.cc")
    # drop other targets' kernels and test code
    list(FILTER ei_srcs EXCLUDE REGEX "/(cmsis|cmsis_nn|arc_mli|xtensa|ceva|ethos_u|test|tests|examples)/")
    list(APPEND srcs ${ei_srcs})
    list(APPEND priv_incs
        "${EI_DIR}"
        "${EI_DIR}/edge-impulse-sdk"
        "${EI_DIR}/edge-impulse-sdk/third_party/flatbuffers/include"
        "${EI_DIR}/edge-impulse-sdk/third_party/gemmlowp"
        "${EI_DIR}/edge-impulse-sdk/third_party/ruy"
        "${EI_DIR}/edge-impulse-sdk/porting/espressif/ESP-NN/include"
        "${EI_DIR}/edge-impulse-sdk/porting/espressif/ESP-NN/src/common")
    set_source_files_properties(${ei_srcs} PROPERTIES COMPILE_OPTIONS "-w")
    message(STATUS "camera_vision: Edge Impulse model found in ${EI_DIR}")
else()
    message(STATUS "camera_vision: no Edge Impulse model in ${EI_DIR}, building stub")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS ${priv_incs}
                       PRIV_REQUIRES app_config centroid_tracker esp32-camera esp_psram esp_timer)

if(EXISTS "${EI_DIR}/edge-impulse-sdk")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        EI_PORTING_ESPRESSIF=1 EI_CLASSIFIER_TFLITE_ENABLE_ESP_NN=1)
endif()
