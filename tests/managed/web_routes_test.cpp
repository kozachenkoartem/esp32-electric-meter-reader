extern "C" {
#include "meter_web.h"
#include "meter_status.h"
#include "bench_generator.h"
#include "pulse_counter.h"
}
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

asm(R"(
.pushsection .rodata
.global _binary_index_html_start
_binary_index_html_start:
.ascii "<html>meter-test</html>"
.byte 0
.global _binary_index_html_end
_binary_index_html_end:
.popsection
)");

namespace {
struct Response { int status=200;std::string body; };
std::map<std::string,httpd_uri_t> routes;
bool authorized;
unsigned measurements;
Response& response(httpd_req_t* req) { return *static_cast<Response*>(req->test_data); }
esp_err_t authorize(httpd_req_t* request,void* context) {
    assert(context==&authorized);
    if(authorized)return ESP_OK;
    response(request).status=401;response(request).body="login-required";return ESP_ERR_INVALID_STATE;
}
Response request(const char* path) {
    Response out;const auto& route=routes.at(path);httpd_req_t req{};req.uri=path;req.user_ctx=route.user_ctx;req.test_data=&out;
    assert(route.handler(&req)==ESP_OK);return out;
}
}
extern "C" esp_err_t httpd_register_uri_handler(httpd_handle_t,const httpd_uri_t* route) { assert(routes.emplace(route->uri,*route).second);return ESP_OK; }
extern "C" esp_err_t httpd_resp_set_type(httpd_req_t*,const char*) { return ESP_OK; }
extern "C" esp_err_t httpd_resp_set_hdr(httpd_req_t*,const char*,const char*) { return ESP_OK; }
extern "C" esp_err_t httpd_resp_send(httpd_req_t* req,const char* data,ssize_t size) { response(req).body.assign(data,static_cast<size_t>(size));return ESP_OK; }
extern "C" esp_err_t httpd_resp_sendstr(httpd_req_t* req,const char* data) { response(req).body=data;return ESP_OK; }
extern "C" esp_err_t httpd_resp_send_err(httpd_req_t* req,int status,const char* text) { response(req).status=status;response(req).body=text;return ESP_OK; }
extern "C" size_t httpd_req_get_url_query_len(httpd_req_t*) { return 0; }
extern "C" esp_err_t httpd_req_get_url_query_str(httpd_req_t*,char*,size_t) { return ESP_FAIL; }
extern "C" esp_err_t httpd_query_key_value(const char*,const char*,char*,size_t) { return ESP_FAIL; }
extern "C" bool meter_status_json(const char*,uint64_t,uint64_t,char* out,size_t size) { ++measurements;return static_cast<size_t>(snprintf(out,size,"{\"marker\":\"meter-data\"}"))<size; }
extern "C" bool bench_generator_result(unsigned,bench_result_t*) { return false; }
extern "C" bool pulse_counter_trace(unsigned,pulse_trace_t*) { return false; }

int main()
{
    assert(meter_web_register(nullptr,authorize,&authorized)==ESP_ERR_INVALID_ARG);
    assert(meter_web_register(reinterpret_cast<void*>(1),nullptr,&authorized)==ESP_ERR_INVALID_ARG);
    assert(meter_web_register(reinterpret_cast<void*>(1),authorize,&authorized)==ESP_OK);
    assert(routes.size()==4&&meter_web_route_count()==routes.size());
    auto out=request("/api/v1/status");
    assert(out.status==401&&out.body=="login-required"&&measurements==0);
    out=request("/api/v1/bench/results");assert(out.status==401&&out.body=="login-required");
    out=request("/api/v1/bench/edges");assert(out.status==401&&out.body=="login-required");
    out=request("/meter");assert(out.status==200&&out.body=="<html>meter-test</html>");
    authorized=true;
    out=request("/api/v1/status");assert(out.status==200&&out.body=="{\"marker\":\"meter-data\"}"&&measurements==1);
    out=request("/api/v1/bench/results");assert(out.status==200&&out.body=="{\"mode\":\"test\",\"results\":[]}");
    out=request("/api/v1/bench/edges");assert(out.status==200&&out.body=="{\"mode\":\"test\",\"events\":[]}");
}
