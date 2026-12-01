idf_component_register(SRCS "meter_storage.c" INCLUDE_DIRS "include" REQUIRES meter_state nvs_flash esp_timer esp_hw_support esp_partition bench_generator pulse_counter meter_persistence)
if(CONFIG_METER_TEST_MODE)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_partition_erase_range")
endif()
