idf_component_register(SRCS "meter_telemetry.c" INCLUDE_DIRS "include" REQUIRES mqtt meter_status meter_network device_diagnostics esp_timer)
