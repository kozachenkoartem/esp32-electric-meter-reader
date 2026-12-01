idf_component_register(SRCS "../nvs_capacity_test.cpp" INCLUDE_DIRS "."
    REQUIRES meter_persistence device_storage nvs_flash esp_partition)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
