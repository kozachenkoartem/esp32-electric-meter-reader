#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <sys/types.h>
typedef void* httpd_handle_t;
typedef struct { const char* uri;void* user_ctx;void* test_data;int content_len;int method; } httpd_req_t;
typedef struct { const char* uri;int method;esp_err_t (*handler)(httpd_req_t*);void* user_ctx; } httpd_uri_t;
enum { HTTP_GET=0,HTTPD_500_INTERNAL_SERVER_ERROR=500,HTTPD_400_BAD_REQUEST=400 };
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t httpd_register_uri_handler(httpd_handle_t,const httpd_uri_t*);
esp_err_t httpd_resp_set_type(httpd_req_t*,const char*);
esp_err_t httpd_resp_set_hdr(httpd_req_t*,const char*,const char*);
esp_err_t httpd_resp_send(httpd_req_t*,const char*,ssize_t);
esp_err_t httpd_resp_sendstr(httpd_req_t*,const char*);
esp_err_t httpd_resp_send_err(httpd_req_t*,int,const char*);
size_t httpd_req_get_url_query_len(httpd_req_t*);
esp_err_t httpd_req_get_url_query_str(httpd_req_t*,char*,size_t);
esp_err_t httpd_query_key_value(const char*,const char*,char*,size_t);
size_t httpd_req_get_hdr_value_len(httpd_req_t*,const char*);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*,const char*,char*,size_t);
int httpd_req_recv(httpd_req_t*,char*,size_t);
esp_err_t httpd_resp_set_status(httpd_req_t*,const char*);
#define HTTPD_SOCK_ERR_TIMEOUT -11
#ifdef __cplusplus
}
#endif
