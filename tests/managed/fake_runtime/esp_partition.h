#pragma once
#include <stdint.h>
typedef int esp_partition_subtype_t;
typedef struct { uint8_t type,subtype;uint32_t address,size;char label[17]; } esp_partition_t;
enum { ESP_PARTITION_TYPE_APP=0,ESP_PARTITION_TYPE_DATA=1 };
#ifdef __cplusplus
extern "C" {
#endif
const esp_partition_t* esp_partition_find_first(int,int,const char*);
#ifdef __cplusplus
}
#endif
