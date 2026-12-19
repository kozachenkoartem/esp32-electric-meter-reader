#pragma once
#include "FreeRTOS.h"
typedef void *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned length,unsigned size);
int xQueueSend(QueueHandle_t queue,const void *value,unsigned timeout);
int xQueueReceive(QueueHandle_t queue,void *value,unsigned timeout);
void xQueueReset(QueueHandle_t queue);
