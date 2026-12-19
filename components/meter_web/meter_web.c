#include "meter_web.h"
#include "meter_status.h"
#include "esp_http_server.h"
#include "bench_generator.h"
#include "pulse_counter.h"
#include "sdkconfig.h"
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>

static char s_response[METER_STATUS_RESPONSE_BYTES];
static meter_web_authorize_t s_authorize;
static void *s_context;
extern const char index_start[] asm("_binary_index_html_start");
extern const char index_end[] asm("_binary_index_html_end");

static esp_err_t index_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, index_start, index_end - index_start - 1);
}
static esp_err_t status_handler(httpd_req_t *request)
{
    if (s_authorize(request,s_context) != ESP_OK) return ESP_OK;
    if (!meter_status_json("status", 0, 0, s_response, sizeof(s_response))) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Status unavailable");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, s_response);
}
#if CONFIG_METER_TEST_MODE
static esp_err_t results_handler(httpd_req_t *request)
{
    if (s_authorize(request,s_context) != ESP_OK) return ESP_OK;
    size_t used = snprintf(s_response, sizeof(s_response), "{\"mode\":\"test\",\"results\":[");
    bench_result_t result;
    for (unsigned i = 0; bench_generator_result(i, &result); ++i) {
        int size = snprintf(s_response + used, sizeof(s_response) - used,
            "%s{\"rate_millihz\":%u,\"width_us\":%u,\"generated\":\"%" PRIu64 "\",\"matched\":\"%" PRIu64 "\",\"missing\":\"%" PRIu64 "\",\"extra\":\"%" PRIu64 "\",\"period_min_us\":%" PRIi64 ",\"period_max_us\":%" PRIi64 ",\"high_min_us\":%" PRIi64 ",\"high_max_us\":%" PRIi64 ",\"timing_error\":%s}",
            i ? "," : "", result.rate_millihz, result.width_us, result.generated, result.matched,
            result.missing, result.extra, result.period_min_us, result.period_max_us, result.high_min_us,
            result.high_max_us, result.timing_error ? "true" : "false");
        if (size < 0 || (size_t)size >= sizeof(s_response) - used - 3) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Result capacity exceeded");
        used += size;
    }
    snprintf(s_response + used, sizeof(s_response) - used, "]}");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, s_response);
}
#endif
#if CONFIG_METER_TEST_TRACE
static esp_err_t edges_handler(httpd_req_t *request)
{
    if (s_authorize(request,s_context) != ESP_OK) return ESP_OK;
    char query[40], text[12];
    unsigned offset = 0;
    if (httpd_req_get_url_query_len(request) >= sizeof(query)) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid offset");
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK && httpd_query_key_value(query, "offset", text, sizeof(text)) == ESP_OK) {
        char *end;
        unsigned long value = strtoul(text, &end, 10);
        if (*end || value > 512) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid offset");
        offset = value;
    }
    size_t used = snprintf(s_response, sizeof(s_response), "{\"mode\":\"test\",\"events\":[");
    pulse_trace_t event;
    for (unsigned i = offset; i < offset + 16 && pulse_counter_trace(i, &event); ++i) {
        int size = snprintf(s_response + used, sizeof(s_response) - used,
            "%s{\"t_us\":%" PRIi64 ",\"level\":%d,\"led\":%d,\"processed_us\":%" PRIi64 ",\"before_level\":%d,\"armed\":%s,\"changed_us\":%" PRIi64 ",\"accepted\":%s}",
            i != offset ? "," : "", event.timestamp_us, event.level, event.led_level, event.processed_us,
            event.before_level, event.before_armed ? "true" : "false", event.changed_us, event.accepted ? "true" : "false");
        if (size < 0 || (size_t)size >= sizeof(s_response) - used - 3) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Trace capacity exceeded");
        used += size;
    }
    snprintf(s_response + used, sizeof(s_response) - used, "]}");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, s_response);
}
#endif
unsigned meter_web_route_count(void)
{
    unsigned routes = 2;
#if CONFIG_METER_TEST_MODE
    ++routes;
#endif
#if CONFIG_METER_TEST_TRACE
    ++routes;
#endif
    return routes;
}

esp_err_t meter_web_register(httpd_handle_t server, meter_web_authorize_t authorize, void *context)
{
    if (!server || !authorize) return ESP_ERR_INVALID_ARG;
    s_authorize = authorize;
    s_context = context;
    esp_err_t error;
    const httpd_uri_t index = {.uri = "/meter", .method = HTTP_GET, .handler = index_handler};
    const httpd_uri_t status = {.uri = "/api/v1/status", .method = HTTP_GET, .handler = status_handler};
    if ((error = httpd_register_uri_handler(server, &index)) != ESP_OK) return error;
    if ((error = httpd_register_uri_handler(server, &status)) != ESP_OK) return error;
#if CONFIG_METER_TEST_MODE
    const httpd_uri_t results = {.uri = "/api/v1/bench/results", .method = HTTP_GET, .handler = results_handler};
    if ((error = httpd_register_uri_handler(server, &results)) != ESP_OK) return error;
#endif
#if CONFIG_METER_TEST_TRACE
    const httpd_uri_t edges = {.uri = "/api/v1/bench/edges", .method = HTTP_GET, .handler = edges_handler};
    if ((error = httpd_register_uri_handler(server, &edges)) != ESP_OK) return error;
#endif
    return ESP_OK;
}
