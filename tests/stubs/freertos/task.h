#pragma once
typedef void *TaskHandle_t;
unsigned ulTaskNotifyTake(int clear, unsigned ticks);
void xTaskNotifyGive(TaskHandle_t task);
#include <stddef.h>
void vTaskDelay(unsigned ticks);
void vTaskDelete(void *task);
int xTaskCreate(void (*entry)(void *), const char *name, unsigned stack, void *arg, unsigned priority, void *handle);
