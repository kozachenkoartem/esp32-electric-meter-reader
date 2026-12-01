#pragma once
#include <stdio.h>
#define ESP_LOGE(tag,format,...) do { (void)(tag);if(0)printf(format,##__VA_ARGS__); } while(0)
#define ESP_LOGW(tag,format,...) ESP_LOGE(tag,format,##__VA_ARGS__)
#define ESP_LOGI(tag,format,...) ESP_LOGE(tag,format,##__VA_ARGS__)
