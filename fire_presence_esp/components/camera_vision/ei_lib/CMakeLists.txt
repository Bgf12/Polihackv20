# ei_lib: builds the Edge Impulse SDK + model from ../ei_model as its own
# library, so third-party flags (-w, -fno-strict-aliasing, IDF-4 macro shim)
# never touch the firmware's own code. Only camera_vision depends on it.
# Registered through EXTRA_COMPONENT_DIRS in the top-level CMakeLists.txt.
get_filename_component(EI_DIR "${CMAKE_CURRENT_LIST_DIR}/../ei_model" ABSOLUTE)
set(EI_SDK "${EI_DIR}/edge-impulse-sdk")

if(EXISTS "${EI_SDK}")
    file(GLOB_RECURSE ei_srcs
        "${EI_DIR}/tflite-model/*.cpp"
        "${EI_SDK}/classifier/*.cpp"
        "${EI_SDK}/dsp/*.c" "${EI_SDK}/dsp/*.cpp"
        "${EI_SDK}/tensorflow/lite/*.c" "${EI_SDK}/tensorflow/lite/*.cpp" "${EI_SDK}/tensorflow/lite/*.cc")
    # Espressif porting layer only (not other boards, not ESP-NN: see below)
    file(GLOB ei_port "${EI_SDK}/porting/espressif/*.cpp" "${EI_SDK}/porting/espressif/*.c")
    list(APPEND ei_srcs ${ei_port})
    list(FILTER ei_srcs EXCLUDE REGEX "/(CMSIS|cmsis|cmsis_nn|arc_mli|xtensa|ceva|ethos_u|test|tests|examples)/")
    set(ei_incs "${EI_DIR}" "${EI_SDK}"
        "${EI_SDK}/third_party/flatbuffers/include"
        "${EI_SDK}/third_party/gemmlowp"
        "${EI_SDK}/third_party/ruy")
    idf_component_register(SRCS ${ei_srcs}
                           INCLUDE_DIRS ${ei_incs}
                           PRIV_REQUIRES freertos esp_timer)
    # ESP-NN is OFF: this export ships no ESP32-S3 assembly (.S) kernels, so
    # its S3 path cannot link. Reference TFLM kernels are used instead.
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        EI_PORTING_ESPRESSIF=1 EI_PORTING_ARDUINO=0
        EI_CLASSIFIER_TFLITE_ENABLE_ESP_NN=0
        TF_LITE_STATIC_MEMORY)
    # portTICK_RATE_MS was removed in ESP-IDF 5; the SDK still uses it.
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "portTICK_RATE_MS=portTICK_PERIOD_MS")
    # third-party code: no warnings; it type-puns floats (numpy.hpp)
    target_compile_options(${COMPONENT_LIB} PRIVATE -w -fno-strict-aliasing)
else()
    idf_component_register()   # no model: empty library, camera_vision builds its stub
endif()
