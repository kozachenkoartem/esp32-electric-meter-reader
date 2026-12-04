#include "meter_correction_http.hpp"
#include "meter_correction_command.hpp"
#include "device_web/json.hpp"
#include <cstring>

namespace meter {
namespace {
constexpr size_t kBodyBytes=1024;
esp_err_t response(httpd_req_t* request,const char* status,const std::string& body)
{
    httpd_resp_set_status(request,status);
    httpd_resp_set_type(request,"application/json");
    return httpd_resp_send(request,body.data(),body.size());
}
}
esp_err_t handle_correction(httpd_req_t* request,device_web::AuthHttp& auth,uint64_t now_ms,
                            const meter_snapshot_t& state,CorrectionSubmit submit)
{
    if(!request||!submit||request->method!=HTTP_POST)return ESP_FAIL;
    httpd_resp_set_hdr(request,"Cache-Control","no-store");
    httpd_resp_set_hdr(request,"X-Content-Type-Options","nosniff");
    if(!auth.same_origin(request))return response(request,"403 Forbidden","{\"error\":\"Cross-origin request denied\"}");
    const auto access=auth.authorize(request,true,false,now_ms);
    if(access!=device_auth::AuthResult::Ok)return auth.reject_access(request,access);
    if(request->content_len<=0||static_cast<size_t>(request->content_len)>kBodyBytes){
        httpd_resp_set_hdr(request,"Connection","close");
        response(request,"413 Payload Too Large","{\"error\":\"Invalid request size\"}");
        return ESP_FAIL;
    }
    std::string body(request->content_len,'\0');
    size_t received=0;
    while(received<body.size()){
        const int count=httpd_req_recv(request,body.data()+received,body.size()-received);
        if(count<=0)return ESP_FAIL;
        received+=static_cast<size_t>(count);
    }
    const auto content_size=httpd_req_get_hdr_value_len(request,"Content-Type");
    if(!content_size||content_size>kBodyBytes)return response(request,"400 Bad Request","{\"error\":\"Invalid content type\"}");
    std::string content_type(content_size+1,'\0');
    if(httpd_req_get_hdr_value_str(request,"Content-Type",content_type.data(),content_type.size())!=ESP_OK)return ESP_FAIL;
    content_type.resize(content_size);
    meter_correction_request_t command{};
    const bool execute=std::strcmp(request->uri,"/api/meter/correction")==0;
    if(!execute&&std::strcmp(request->uri,"/api/meter/correction/prepare")!=0)
        return response(request,"400 Bad Request","{\"error\":\"Invalid request path\"}");
    if(!parse_correction_command(content_type,body,state.record.device_id,state.record.meter_id,execute,&command))
        return response(request,"400 Bad Request","{\"error\":\"Invalid correction command\"}");
    if(!execute)return response(request,"200 OK","{\"operation_id\":"+device_web::json_quote(command.operation_id)+"}");
    const auto result=correction_response(submit(&command));
    return response(request,result.status,"{\"operation_id\":"+device_web::json_quote(command.operation_id)+
        ",\"status\":"+device_web::json_quote(result.result)+"}");
}
}
