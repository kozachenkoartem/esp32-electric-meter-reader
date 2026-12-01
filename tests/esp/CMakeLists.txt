cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../../components/meter_persistence"
    "${CMAKE_CURRENT_LIST_DIR}/../../shared/esp-device-components/components/device_storage")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(meter_nvs_capacity_test)
