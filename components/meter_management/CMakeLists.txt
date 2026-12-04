idf_component_register(SRCS "meter_management.cpp" "meter_checkpoint.cpp" "meter_ota.cpp" "meter_event_store.cpp" "meter_image_descriptor.cpp" "meter_image_esp.cpp" "meter_correction_event.cpp" "meter_correction_id.cpp" "meter_correction_command.cpp" "meter_correction_http.cpp" INCLUDE_DIRS "include"
    REQUIRES meter_network meter_state meter_status meter_storage meter_web pulse_counter
             device_auth device_tls device_web device_ota event_journal esp_https_server esp_timer esp_app_format mbedtls
    EMBED_TXTFILES "meter_extension.js")
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
target_link_libraries(${COMPONENT_LIB} "-u meter_image_capabilities")
