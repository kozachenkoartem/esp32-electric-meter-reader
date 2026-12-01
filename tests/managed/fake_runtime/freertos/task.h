#pragma once
#include "FreeRTOS.h"
typedef void* TaskHandle_t;
#ifdef __cplusplus
extern "C" {
#endif
TaskHandle_t xTaskCreateStatic(void (*entry)(void*), const char*, unsigned, void*, unsigned, StackType_t*, StaticTask_t*);
BaseType_t xTaskCreate(void (*entry)(void*), const char*, unsigned, void*, unsigned, TaskHandle_t*);
void vTaskDelete(TaskHandle_t task);
void xTaskNotifyGive(TaskHandle_t task);
unsigned ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
void vTaskDelay(TickType_t ticks);
#ifdef __cplusplus
}
#endif
