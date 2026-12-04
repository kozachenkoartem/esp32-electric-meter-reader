#pragma once
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
typedef int esp_partition_subtype_t;
typedef struct { uint8_t type,subtype;uint32_t address,size;char label[17]; } esp_partition_t;
enum { ESP_PARTITION_TYPE_APP=0,ESP_PARTITION_TYPE_DATA=1 };
#ifdef __cplusplus
extern "C" {
#endif
const esp_partition_t* esp_partition_find_first(int,int,const char*);
esp_err_t esp_partition_read(const esp_partition_t*,size_t,void*,size_t);
#ifdef __cplusplus
}
#endif
