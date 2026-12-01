#pragma once
#include "esp_err.h"
#include <stdint.h>
typedef struct { uint32_t offset,size; } esp_partition_pos_t;
typedef struct { uint32_t image_len; } esp_image_metadata_t;
#define ESP_IMAGE_VERIFY 0
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_image_verify(int,const esp_partition_pos_t*,esp_image_metadata_t*);
#ifdef __cplusplus
}
#endif
