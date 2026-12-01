idf_component_register(SRCS "pulse_logic.c" "pulse_observer.c" "pulse_restart_control.c" "pulse_counter.c" INCLUDE_DIRS "include"
                       REQUIRES esp_driver_gpio esp_timer)
