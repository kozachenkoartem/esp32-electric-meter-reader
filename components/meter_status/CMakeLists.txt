idf_component_register(SRCS "meter_status.c" INCLUDE_DIRS "include"
                       REQUIRES meter_state pulse_counter bench_generator meter_network device_diagnostics json esp_app_format esp_system esp_hw_support heap)
