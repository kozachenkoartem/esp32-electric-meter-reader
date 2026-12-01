#pragma once
#include "FreeRTOS.h"
typedef void* QueueHandle_t;
QueueHandle_t xQueueCreateStatic(unsigned length, unsigned size, uint8_t*, StaticQueue_t*);
BaseType_t xQueueSendFromISR(QueueHandle_t queue, const void* value, BaseType_t* woken);
BaseType_t xQueueReceive(QueueHandle_t queue, void* value, TickType_t ticks);
unsigned uxQueueMessagesWaiting(QueueHandle_t queue);
