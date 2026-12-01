cmake_minimum_required(VERSION 3.16)
project(meter_managed_tests LANGUAGES C CXX)
enable_testing()
set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(SHARED "${ROOT}/shared/esp-device-components/components")
add_subdirectory("${SHARED}/device_network" shared-network)
add_executable(config_store_test config_store_test.cpp "${ROOT}/components/meter_persistence/meter_persistence.c")
target_compile_features(config_store_test PRIVATE cxx_std_17)
target_compile_options(config_store_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_compile_options(config_store_test PRIVATE -fsanitize=address,undefined)
target_link_options(config_store_test PRIVATE -fsanitize=address,undefined)
target_include_directories(config_store_test PRIVATE "${ROOT}/tests/stubs" "${ROOT}/components/meter_network/include"
    "${ROOT}/components/meter_persistence/include" "${SHARED}/device_storage/include")
target_link_libraries(config_store_test PRIVATE device_network)
add_test(NAME config_store_test COMMAND config_store_test)
find_package(Threads REQUIRED)
add_executable(pulse_receiver_test pulse_receiver_test.cpp fake_runtime/runtime.cpp
    "${ROOT}/components/pulse_counter/pulse_counter.c"
    "${ROOT}/components/pulse_counter/pulse_logic.c"
    "${ROOT}/components/pulse_counter/pulse_observer.c"
    "${ROOT}/components/pulse_counter/pulse_restart_control.c")
target_compile_features(pulse_receiver_test PRIVATE cxx_std_17)
target_compile_options(pulse_receiver_test PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter -UNDEBUG)
target_compile_options(pulse_receiver_test PRIVATE -fsanitize=address,undefined)
target_link_options(pulse_receiver_test PRIVATE -fsanitize=address,undefined)
target_include_directories(pulse_receiver_test PRIVATE fake_runtime "${ROOT}/components/pulse_counter/include")
target_link_libraries(pulse_receiver_test PRIVATE Threads::Threads)
add_test(NAME pulse_receiver_test COMMAND pulse_receiver_test)
set_tests_properties(pulse_receiver_test PROPERTIES TIMEOUT 10)
add_executable(storage_checkpoint_test storage_checkpoint_test.cpp fake_runtime/runtime.cpp
    "${ROOT}/components/meter_storage/meter_storage.c"
    "${ROOT}/components/meter_state/meter_state.c"
    "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(storage_checkpoint_test PRIVATE cxx_std_17)
target_compile_options(storage_checkpoint_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(storage_checkpoint_test PRIVATE -fsanitize=address,undefined)
target_include_directories(storage_checkpoint_test PRIVATE fake_runtime "${ROOT}/components/meter_storage/include"
    "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_persistence/include")
target_link_libraries(storage_checkpoint_test PRIVATE Threads::Threads m)
foreach(scenario seal timeout error read_error)
    add_test(NAME storage_checkpoint_${scenario} COMMAND storage_checkpoint_test ${scenario})
    set_tests_properties(storage_checkpoint_${scenario} PROPERTIES TIMEOUT 10)
endforeach()
set(ESP_IDF_SOURCE_PATH "$ENV{IDF_PATH}" CACHE PATH "ESP-IDF source for cJSON")
if(EXISTS "${ESP_IDF_SOURCE_PATH}/components/json/cJSON/cJSON.c")
    add_library(status_cjson "${ESP_IDF_SOURCE_PATH}/components/json/cJSON/cJSON.c")
    target_include_directories(status_cjson PUBLIC "${ESP_IDF_SOURCE_PATH}/components/json/cJSON")
else()
    find_path(CJSON_INCLUDE_DIR cJSON.h PATH_SUFFIXES cjson REQUIRED)
    find_library(CJSON_LIBRARY cjson REQUIRED)
    add_library(status_cjson INTERFACE)
    target_include_directories(status_cjson INTERFACE "${CJSON_INCLUDE_DIR}")
    target_link_libraries(status_cjson INTERFACE "${CJSON_LIBRARY}")
endif()
add_executable(status_serializer_test status_serializer_test.cpp
    "${ROOT}/components/meter_status/meter_status.c" "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(status_serializer_test PRIVATE cxx_std_17)
target_compile_options(status_serializer_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(status_serializer_test PRIVATE -fsanitize=address,undefined)
target_include_directories(status_serializer_test PRIVATE fake_runtime "${ROOT}/components/meter_status/include"
    "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_network/include"
    "${ROOT}/components/pulse_counter/include" "${ROOT}/components/bench_generator/include")
target_link_libraries(status_serializer_test PRIVATE status_cjson m)
add_test(NAME status_serializer_test COMMAND status_serializer_test)
add_executable(web_routes_test web_routes_test.cpp "${ROOT}/components/meter_web/meter_web.c")
target_compile_features(web_routes_test PRIVATE cxx_std_17)
target_compile_definitions(web_routes_test PRIVATE CONFIG_METER_TEST_TRACE=1)
target_compile_options(web_routes_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(web_routes_test PRIVATE -fsanitize=address,undefined)
target_include_directories(web_routes_test PRIVATE fake_runtime "${ROOT}/components/meter_web/include"
    "${ROOT}/components/meter_status/include" "${ROOT}/components/pulse_counter/include" "${ROOT}/components/bench_generator/include")
add_test(NAME web_routes_test COMMAND web_routes_test)
add_executable(checkpoint_prepare_test checkpoint_prepare_test.cpp
    "${ROOT}/components/meter_management/meter_checkpoint.cpp" "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(checkpoint_prepare_test PRIVATE cxx_std_17)
target_compile_options(checkpoint_prepare_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_compile_options(checkpoint_prepare_test PRIVATE -fsanitize=address,undefined)
target_link_options(checkpoint_prepare_test PRIVATE -fsanitize=address,undefined)
target_include_directories(checkpoint_prepare_test PRIVATE fake_runtime "${SHARED}/device_storage/include"
    "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_storage/include"
    "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_status/include"
    "${ROOT}/components/pulse_counter/include")
target_link_libraries(checkpoint_prepare_test PRIVATE status_cjson m)
add_test(NAME checkpoint_prepare_test COMMAND checkpoint_prepare_test)
add_executable(ota_lifecycle_test ota_lifecycle_test.cpp fake_runtime/runtime.cpp
    "${ROOT}/components/meter_management/meter_ota.cpp"
    "${ROOT}/components/meter_management/meter_checkpoint.cpp" "${ROOT}/components/meter_state/meter_math.c"
    "${SHARED}/device_web/src/ota_upload.cpp" "${SHARED}/device_ota/src/transaction.cpp"
    "${SHARED}/device_web/src/json.cpp"
    "${SHARED}/device_ota/src/target_esp.cpp" "${SHARED}/device_ota/src/journal.cpp"
    "${SHARED}/device_ota/src/recovery.cpp" "${SHARED}/device_ota/src/kv_audit.cpp"
    "${SHARED}/device_ota/src/boot_guard_esp.cpp" "${SHARED}/device_ota/src/boot_health.cpp")
target_compile_features(ota_lifecycle_test PRIVATE cxx_std_17)
target_compile_definitions(ota_lifecycle_test PRIVATE CONFIG_ESP_TASK_WDT_TIMEOUT_S=5)
target_compile_options(ota_lifecycle_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_compile_options(ota_lifecycle_test PRIVATE -fsanitize=address,undefined)
target_link_options(ota_lifecycle_test PRIVATE -fsanitize=address,undefined)
target_include_directories(ota_lifecycle_test PRIVATE fake_runtime "${SHARED}/device_web/include"
    "${SHARED}/device_ota/include" "${SHARED}/device_storage/include"
    "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_network/include"
    "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_storage/include"
    "${ROOT}/components/meter_persistence/include"
    "${ROOT}/components/bench_generator/include"
    "${ROOT}/components/meter_status/include" "${ROOT}/components/pulse_counter/include")
target_link_libraries(ota_lifecycle_test PRIVATE status_cjson Threads::Threads m)
foreach(scenario success counter_error metadata_error cancel uncertain rollback forward_error forward_success baseline task_error pending_task_error abandoned)
    add_test(NAME ota_lifecycle_${scenario} COMMAND ota_lifecycle_test ${scenario})
    set_tests_properties(ota_lifecycle_${scenario} PROPERTIES TIMEOUT 10)
endforeach()
