cmake_minimum_required(VERSION 3.16)
project(meter_managed_tests LANGUAGES C CXX)
enable_testing()
set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(SHARED "${ROOT}/shared/esp-device-components/components")
add_subdirectory("${SHARED}/device_network" shared-network)
add_subdirectory("${SHARED}/device_ota" shared-ota)
add_executable(ota_audit_test ota_audit_test.cpp)
target_compile_features(ota_audit_test PRIVATE cxx_std_17)
target_compile_options(ota_audit_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(ota_audit_test PRIVATE -fsanitize=address,undefined)
target_include_directories(ota_audit_test PRIVATE "${ROOT}/components/meter_management/include")
target_link_libraries(ota_audit_test PRIVATE device_ota)
add_test(NAME ota_audit_test COMMAND ota_audit_test)
add_executable(event_history_test event_history_test.cpp "${SHARED}/device_web/src/json.cpp"
    "${SHARED}/device_web/src/journal.cpp" "${SHARED}/device_web/src/journal_store.cpp"
    "${ROOT}/components/meter_management/meter_correction_event.cpp" "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(event_history_test PRIVATE cxx_std_17)
target_compile_options(event_history_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(event_history_test PRIVATE -fsanitize=address,undefined)
target_include_directories(event_history_test PRIVATE "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_state/include")
target_include_directories(event_history_test PRIVATE "${SHARED}/device_web/include")
target_link_libraries(event_history_test PRIVATE device_ota device_network status_cjson)
add_test(NAME event_history_test COMMAND event_history_test)
add_executable(image_compatibility_test image_compatibility_test.cpp "${ROOT}/components/meter_management/meter_image_esp.cpp")
target_compile_features(image_compatibility_test PRIVATE cxx_std_17)
target_compile_options(image_compatibility_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(image_compatibility_test PRIVATE -fsanitize=address,undefined)
target_include_directories(image_compatibility_test PRIVATE fake_runtime "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_state/include")
add_test(NAME image_compatibility_test COMMAND image_compatibility_test)
find_package(OpenSSL REQUIRED)
add_executable(correction_id_test correction_id_test.cpp "${ROOT}/components/meter_management/meter_correction_id.cpp")
target_compile_features(correction_id_test PRIVATE cxx_std_17)
target_compile_options(correction_id_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(correction_id_test PRIVATE -fsanitize=address,undefined)
target_include_directories(correction_id_test PRIVATE fake_runtime "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_state/include")
target_link_libraries(correction_id_test PRIVATE OpenSSL::Crypto)
add_test(NAME correction_id_test COMMAND correction_id_test)
add_executable(correction_command_test correction_command_test.cpp "${ROOT}/components/meter_management/meter_correction_command.cpp"
    "${ROOT}/components/meter_management/meter_correction_id.cpp" "${ROOT}/components/meter_state/meter_math.c" "${SHARED}/device_web/src/json.cpp")
target_compile_features(correction_command_test PRIVATE cxx_std_17)
target_compile_options(correction_command_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(correction_command_test PRIVATE -fsanitize=address,undefined)
target_include_directories(correction_command_test PRIVATE fake_runtime "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_state/include" "${SHARED}/device_web/include")
target_link_libraries(correction_command_test PRIVATE OpenSSL::Crypto status_cjson m)
add_test(NAME correction_command_test COMMAND correction_command_test)
add_subdirectory("${SHARED}/device_web" shared-web)
add_executable(correction_http_test correction_http_test.cpp "${ROOT}/components/meter_management/meter_correction_http.cpp"
    "${ROOT}/components/meter_management/meter_correction_command.cpp" "${ROOT}/components/meter_management/meter_correction_id.cpp"
    "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(correction_http_test PRIVATE cxx_std_17)
target_compile_options(correction_http_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(correction_http_test PRIVATE -fsanitize=address,undefined)
target_include_directories(correction_http_test PRIVATE "${SHARED}/device_web/tests/fake_esp" fake_runtime
    "${ROOT}/components/meter_management/include" "${ROOT}/components/meter_state/include")
target_link_libraries(correction_http_test PRIVATE device_web OpenSSL::Crypto m)
add_test(NAME correction_http_test COMMAND correction_http_test)
find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE)
    add_test(NAME meter_extension_test COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/meter_extension_test.mjs")
endif()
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
function(add_storage_fixture target)
    add_executable(${target} storage_checkpoint_test.cpp fake_runtime/runtime.cpp
        "${ROOT}/components/meter_storage/meter_storage.c"
        "${ROOT}/components/meter_state/meter_state.c"
        "${ROOT}/components/meter_state/meter_correction.c"
        "${ROOT}/components/meter_state/meter_math.c")
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    target_include_directories(${target} PRIVATE fake_runtime "${ROOT}/components/meter_storage/include"
        "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_persistence/include")
    target_link_libraries(${target} PRIVATE Threads::Threads m)
endfunction()
add_storage_fixture(storage_checkpoint_test)
add_storage_fixture(storage_uncommissioned_test)
target_compile_definitions(storage_uncommissioned_test PRIVATE CONFIG_METER_TEST_UNCOMMISSIONED=1)
add_test(NAME storage_uncommissioned_initialization COMMAND storage_uncommissioned_test uncommissioned)
set_tests_properties(storage_uncommissioned_initialization PROPERTIES TIMEOUT 10)
function(add_initial_state_fixture target initial device expected)
    add_executable(${target} state_initial_test.cpp fake_runtime/runtime.cpp
        "${ROOT}/components/meter_state/meter_state.c" "${ROOT}/components/meter_state/meter_math.c")
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE CONFIG_METER_TEST_MODE=0 CONFIG_METER_INITIAL_MWH="${initial}" CONFIG_METER_DEVICE_ID="${device}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    target_include_directories(${target} PRIVATE fake_runtime "${ROOT}/components/meter_state/include")
    target_link_libraries(${target} PRIVATE Threads::Threads m)
    add_test(NAME ${target} COMMAND ${target} ${expected})
endfunction()
add_initial_state_fixture(state_initial_missing "" "meter-main" missing)
add_initial_state_fixture(state_initial_malformed "invalid" "meter-main" invalid)
add_initial_state_fixture(state_initial_bad_identity "" "bad/id" invalid)
foreach(scenario seal timeout error read_error v2_restore v2_pending_restore v2_boot_write_uncertain v2_unconfigured_restore v1_unconfigured_reject v2_wrong_identity configured_missing correction_state_install correction_late_pulses correction_uncertain_install correction_finish_writer correction_finish_uncertain correction_recover_unconfirmed correction_begin_writer correction_begin_uncertain correction_begin_overflow)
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
add_subdirectory("${SHARED}/device_diagnostics" shared-diagnostics)
add_executable(meter_telemetry_test "${ROOT}/tests/telemetry_test.c" "${ROOT}/components/meter_telemetry/meter_telemetry.c")
target_include_directories(meter_telemetry_test PRIVATE "${ROOT}/tests/telemetry_stubs"
    "${ROOT}/components/meter_telemetry/include" "${ROOT}/components/meter_status/include"
    "${ROOT}/components/meter_network/include")
target_compile_options(meter_telemetry_test PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter -UNDEBUG)
target_link_libraries(meter_telemetry_test PRIVATE device_diagnostics m)
add_test(NAME meter_telemetry_test COMMAND meter_telemetry_test)
add_test(NAME meter_telemetry_encode_failure COMMAND meter_telemetry_test encode_failure)
add_test(NAME meter_telemetry_enqueue_failure COMMAND meter_telemetry_test enqueue_failure)
add_test(NAME meter_telemetry_ack_timeout COMMAND meter_telemetry_test timeout)
add_test(NAME meter_telemetry_notice_overflow COMMAND meter_telemetry_test overflow)
add_test(NAME meter_telemetry_missing_connect_event COMMAND meter_telemetry_test no_connect)
add_test(NAME meter_telemetry_stop_failure COMMAND meter_telemetry_test stop_failure)
add_test(NAME meter_telemetry_start_destroy_failure COMMAND meter_telemetry_test start_destroy_failure)
add_test(NAME meter_telemetry_enqueue_stall COMMAND meter_telemetry_test enqueue_stall)
add_test(NAME meter_telemetry_error_event COMMAND meter_telemetry_test error_event)
add_test(NAME meter_telemetry_reconnect_soak COMMAND meter_telemetry_test soak)
add_test(NAME meter_telemetry_mqtt_flap_backoff COMMAND meter_telemetry_test mqtt_flap)
add_test(NAME meter_telemetry_late_disconnect COMMAND meter_telemetry_test late_disconnect)
add_test(NAME meter_telemetry_terminal_event_at_deadline COMMAND meter_telemetry_test terminal_boundary)
add_test(NAME meter_telemetry_connected_at_deadline COMMAND meter_telemetry_test connected_boundary)
add_executable(status_serializer_test status_serializer_test.cpp
    "${ROOT}/components/meter_status/meter_status.c" "${ROOT}/components/meter_state/meter_math.c")
target_compile_features(status_serializer_test PRIVATE cxx_std_17)
target_compile_options(status_serializer_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined)
target_link_options(status_serializer_test PRIVATE -fsanitize=address,undefined)
target_include_directories(status_serializer_test PRIVATE fake_runtime "${ROOT}/components/meter_status/include"
    "${ROOT}/components/meter_state/include" "${ROOT}/components/meter_network/include"
    "${ROOT}/components/pulse_counter/include" "${ROOT}/components/bench_generator/include")
target_link_libraries(status_serializer_test PRIVATE device_diagnostics m)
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
    "${SHARED}/device_ota/src/recovery.cpp" "${SHARED}/device_ota/src/kv_audit.cpp" "${SHARED}/device_ota/src/journal_audit.cpp"
    "${ROOT}/components/meter_management/meter_correction_event.cpp" "${ROOT}/components/meter_management/meter_correction_id.cpp"
    "${ROOT}/components/meter_state/meter_correction.c"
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
target_link_libraries(ota_lifecycle_test PRIVATE status_cjson event_journal OpenSSL::Crypto Threads::Threads m)
foreach(scenario success counter_error metadata_error cancel uncertain rollback forward_error forward_success baseline empty_baseline_commission empty_baseline_undefined empty_baseline_stale task_error pending_task_error abandoned history_corrupt history_startup history_network history_write_failure history_pending_recovery history_interrupted_recovery both_audits_failed_recovery history_slow_pending correction_pending pending_history_corrupt pending_history_conflict unconfirmed_history_corrupt unconfirmed_pending_boot correction_unconfirmed correction_transient_install runtime_correction_pending correction_recovery correction_finish_inflight correction_submit correction_runtime_audit_failure correction_format_upgrade uncommissioned commission_submit commission_undefined commission_new commission_invalid commission_aborted commission_pending incompatible_image)
    add_test(NAME ota_lifecycle_${scenario} COMMAND ota_lifecycle_test ${scenario})
    set_tests_properties(ota_lifecycle_${scenario} PROPERTIES TIMEOUT 10)
endforeach()
