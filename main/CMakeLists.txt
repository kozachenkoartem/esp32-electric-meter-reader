idf_component_register(SRCS "main.c" INCLUDE_DIRS "."
                       REQUIRES pulse_counter meter_state meter_storage bench_generator device_network meter_status meter_telemetry meter_web)
