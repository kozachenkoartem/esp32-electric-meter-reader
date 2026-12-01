idf_component_register(SRCS "meter_persistence.c" "meter_persistence_esp.c"
                       INCLUDE_DIRS "include" REQUIRES nvs_flash esp_partition freertos)
