cmake_minimum_required(VERSION 3.16.0)
# Edge Impulse SDK library, kept next to the camera_vision component
# append: PlatformIO passes src/ through EXTRA_COMPONENT_DIRS too
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components/camera_vision/ei_lib")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(fire_presence_esp)
