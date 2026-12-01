#pragma once
#include "esp_err.h"
#include "esp_http_server.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef esp_err_t (*meter_web_authorize_t)(httpd_req_t*,void*);
unsigned meter_web_route_count(void);
esp_err_t meter_web_register(httpd_handle_t server, meter_web_authorize_t authorize, void *context);
#ifdef __cplusplus
}
#endif
