idf_component_register(SRCS "meter_network.cpp" INCLUDE_DIRS "include"
    REQUIRES device_network device_storage device_time meter_persistence esp_wifi esp_netif esp_event esp_timer freertos)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
