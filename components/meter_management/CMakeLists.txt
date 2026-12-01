idf_component_register(SRCS "meter_management.cpp" "meter_checkpoint.cpp" "meter_ota.cpp" INCLUDE_DIRS "include"
    REQUIRES meter_network meter_state meter_status meter_storage meter_web pulse_counter
             device_auth device_tls device_web device_ota esp_https_server esp_timer esp_app_format mbedtls)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
