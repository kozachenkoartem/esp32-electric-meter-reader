#pragma once
typedef struct { char version[32]; unsigned char reserved[224]; } esp_app_desc_t;
#ifdef __cplusplus
extern "C" {
#endif
const esp_app_desc_t* esp_app_get_description(void);
#ifdef __cplusplus
}
#endif
