#include "meter_correction_http.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <cassert>
#include <cstring>

namespace {
struct Storage final : device_auth::CredentialStorage {
    device_auth::StorageResult load(std::vector<uint8_t>* out) const override {
        if(bytes.empty())return device_auth::StorageResult::NotFound;
        *out=bytes;return device_auth::StorageResult::Ok;
    }
    device_auth::StorageResult save(const std::vector<uint8_t>& input) override { bytes=input;return device_auth::StorageResult::Ok; }
    std::vector<uint8_t> bytes;
};
unsigned submissions=0;
meter_correction_decision_t decision=METER_CORRECTION_NEW;
meter_correction_decision_t submit(const meter_correction_request_t*) { ++submissions;return decision; }
}
extern "C" int mbedtls_sha256(const unsigned char* input,size_t size,unsigned char output[32],int is224)
{
    return !is224&&SHA256(input,size,output) ? 0 : -1;
}
size_t httpd_req_get_hdr_value_len(httpd_req_t* req,const char* key) { return req->headers[key].size(); }
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* req,const char* key,char* out,size_t size) {
    const auto& value=req->headers[key];if(size<=value.size())return ESP_FAIL;
    std::memcpy(out,value.c_str(),value.size()+1);return ESP_OK;
}
int httpd_req_recv(httpd_req_t* req,char* out,size_t size) {
    size=std::min(size,req->body.size()-req->position);
    if(!size)return 0;
    std::memcpy(out,req->body.data()+req->position,size);req->position+=size;return static_cast<int>(size);
}
esp_err_t httpd_resp_set_hdr(httpd_req_t* req,const char* key,const char* value) { req->response_headers[key]=value;return ESP_OK; }
esp_err_t httpd_resp_set_status(httpd_req_t* req,const char* value) { req->status=value;return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t* req,const char* value) { req->response_type=value;return ESP_OK; }
esp_err_t httpd_resp_send(httpd_req_t* req,const char* body,long size) { req->response.assign(body,size);return req->fail_send ? ESP_FAIL : ESP_OK; }

int main()
{
    Storage storage;device_auth::StorageFaultLatch latch;
    device_auth::AuthService auth(storage,latch,"operator");
    assert(auth.initialize("bootstrap-secret",false)==device_auth::AuthResult::Ok);
    device_auth::Session session;assert(auth.login("operator","bootstrap-secret",1,&session)==device_auth::AuthResult::Ok);
    device_web::AuthHttp handler(auth,{"__Host-test",1024,1024});
    meter_snapshot_t state{};std::strcpy(state.record.device_id,"meter");std::strcpy(state.record.meter_id,"main");
    const std::string body=R"({"kind":"reading","reading_kwh":"12.345678","impulses_per_kwh":"1600","revision":"7","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})";
    const auto make_request=[&](const char* uri) {
        httpd_req_t req;req.method=HTTP_POST;req.uri=uri;req.body=body;req.content_len=body.size();
        req.headers["Host"]="device.local";req.headers["Origin"]="https://device.local";
        req.headers["Content-Type"]="application/json";req.headers["Cookie"]="__Host-test="+session.token;
        req.headers["X-CSRF-Token"]=session.csrf;return req;
    };
    auto req=make_request("/api/meter/correction/prepare");req.headers["Origin"]="https://evil.local";
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="403 Forbidden"&&!submissions);
    req=make_request("/api/meter/correction/prepare");req.headers.erase("X-CSRF-Token");
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="403 Forbidden"&&!submissions);
    req=make_request("/api/meter/correction/prepare");req.headers.erase("Cookie");
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="401 Unauthorized"&&!submissions);
    req=make_request("/api/meter/correction/prepare");
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="200 OK"&&!submissions);
    const auto start=req.response.find(':')+2;assert(start!=std::string::npos);
    const auto id=req.response.substr(start,32);assert(id.size()==32);
    req=make_request("/api/meter/correction");req.body=body.substr(0,body.size()-1)+",\"operation_id\":\""+id+"\"}";req.content_len=req.body.size();
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="202 Accepted"&&submissions==1);
    assert(req.response.find("\"status\":\"pending\"")!=std::string::npos);
    req.position=0;req.fail_send=true;decision=METER_CORRECTION_REPLAY_PENDING;
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_FAIL&&submissions==2);
    req.fail_send=false;
    req.position=0;decision=METER_CORRECTION_REPLAY_UNCERTAIN;
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.response.find("\"status\":\"uncertain\"")!=std::string::npos&&submissions==3);
    req=make_request("/api/meter/correction");req.content_len=1025;
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_FAIL&&req.status=="413 Payload Too Large"&&submissions==3);
    req=make_request("/api/meter/correction");
    assert(meter::handle_correction(&req,handler,2,state,submit)==ESP_OK&&req.status=="400 Bad Request"&&submissions==3);
}
