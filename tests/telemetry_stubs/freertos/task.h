#pragma once
#include "FreeRTOS.h"
int xTaskCreate(void (*entry)(void *),const char *,unsigned,void *,unsigned,void *);
void vTaskDelay(unsigned ticks);
