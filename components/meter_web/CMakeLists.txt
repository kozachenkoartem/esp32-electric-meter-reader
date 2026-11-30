idf_component_register(SRCS "meter_web.c" INCLUDE_DIRS "include" REQUIRES meter_status esp_http_server bench_generator pulse_counter
                       EMBED_TXTFILES "index.html")
