#include "meter_correction_command.hpp"
#include "meter_correction_id.hpp"
#include "device_web/json.hpp"
#include <cstring>
#include <map>

namespace meter {
bool parse_correction_command(const std::string& content_type,const std::string& body,const char* device_id,
                              const char* meter_id,bool require_operation_id,meter_correction_request_t* request)
{
    constexpr size_t kMaxBody=1024;
    if(!request)return false;
    std::map<std::string,std::string> fields;
    if(!device_web::parse_json(content_type,body,{"kind","reading_kwh","impulses_per_kwh","revision","epoch","boot_id","operation_id"},kMaxBody,&fields))return false;
    const auto kind=fields.find("kind"),reading=fields.find("reading_kwh"),factor=fields.find("impulses_per_kwh"),
        revision=fields.find("revision"),epoch=fields.find("epoch"),boot=fields.find("boot_id"),id=fields.find("operation_id");
    if(kind==fields.end()||reading==fields.end()||factor==fields.end()||revision==fields.end()||
       epoch==fields.end()||boot==fields.end()||(require_operation_id&&id==fields.end()))return false;
    meter_correction_request_t parsed{};
    if(kind->second=="reading")parsed.kind=METER_CORRECTION_READING;
    else if(kind->second=="factor")parsed.kind=METER_CORRECTION_FACTOR;
    else if(kind->second=="commission")parsed.kind=METER_CORRECTION_COMMISSION;
    else return false;
    uint64_t k=0;
    if(!meter_parse_u64(factor->second.c_str(),&k)||!k||k>METER_MAX_IMPULSES_PER_KWH||
       !meter_parse_u64(revision->second.c_str(),&parsed.expected_revision)||
       (parsed.kind==METER_CORRECTION_FACTOR ? !reading->second.empty() : !meter_parse_kwh(reading->second.c_str(),&parsed.requested_mwh))||
       epoch->second.size()>=sizeof(parsed.expected_epoch)||boot->second.size()>=sizeof(parsed.expected_boot_id))return false;
    parsed.requested_k=static_cast<uint32_t>(k);
    std::memcpy(parsed.expected_epoch,epoch->second.c_str(),epoch->second.size()+1);
    std::memcpy(parsed.expected_boot_id,boot->second.c_str(),boot->second.size()+1);
    if(!correction_operation_id(device_id,meter_id,parsed,parsed.operation_id)||
       (id!=fields.end()&&id->second!=parsed.operation_id))return false;
    *request=parsed;
    return true;
}
CorrectionResponse correction_response(meter_correction_decision_t decision)
{
    switch(decision){
    case METER_CORRECTION_NEW:
    case METER_CORRECTION_REPLAY_PENDING: return {"202 Accepted","pending"};
    case METER_CORRECTION_REPLAY_COMPLETE: return {"200 OK","complete"};
    case METER_CORRECTION_REPLAY_UNCERTAIN: return {"200 OK","uncertain"};
    case METER_CORRECTION_CONFLICT: return {"409 Conflict","conflict"};
    case METER_CORRECTION_BUSY: return {"409 Conflict","busy"};
    case METER_CORRECTION_INVALID: return {"400 Bad Request","invalid"};
    case METER_CORRECTION_UNAVAILABLE: return {"503 Service Unavailable","unavailable"};
    }
    return {"503 Service Unavailable","unavailable"};
}
}
