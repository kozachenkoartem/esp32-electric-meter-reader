cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/shared/esp-device-components/components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32-electric-meter-reader)
