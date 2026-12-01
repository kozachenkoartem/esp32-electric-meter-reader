#pragma once
#include <stdint.h>
#include "esp_err.h"
enum { GPIO_NUM_4 = 4, GPIO_NUM_5 = 5, GPIO_MODE_INPUT = 0,
       GPIO_PULLUP_DISABLE = 0, GPIO_PULLUP_ENABLE = 1,
       GPIO_PULLDOWN_DISABLE = 0, GPIO_INTR_DISABLE = 0, GPIO_INTR_ANYEDGE = 1 };
typedef struct { uint64_t pin_bit_mask; int mode, pull_up_en, pull_down_en, intr_type; } gpio_config_t;
esp_err_t gpio_config(const gpio_config_t* config);
int gpio_get_level(int pin);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_isr_handler_add(int pin, void (*handler)(void*), void* arg);
esp_err_t gpio_set_intr_type(int pin, int type);
esp_err_t gpio_intr_enable(int pin);
