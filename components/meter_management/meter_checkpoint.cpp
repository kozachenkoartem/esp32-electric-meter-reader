#include "meter_checkpoint.hpp"
#include "pulse_counter.h"
#include "meter_status.h"
extern "C" {
#include "meter_state.h"
}
#include "cJSON.h"
#include <cstdio>
#include <cstring>
#include <memory>

namespace meter {
namespace {
constexpr char kKey[]="restart_ckpt";
constexpr auto kPauseMs=100U;
constexpr auto kSaveMs=2000U;
constexpr auto kRollbackSaveMs=500U;
constexpr auto kMaxBytes=512U;
bool number(cJSON* object,const char* key,uint64_t value) {
    char text[21];std::snprintf(text,sizeof(text),"%llu",static_cast<unsigned long long>(value));
    return cJSON_AddStringToObject(object,key,text)!=nullptr;
}
bool valid_id(const cJSON* item) {
    if(!cJSON_IsString(item)||std::strlen(item->valuestring)!=32)return false;
    for(const char* c=item->valuestring;*c;++c)if(!std::strchr("0123456789abcdef",*c))return false;
    return true;
}
}

bool RestartCheckpoint::capture_and_save(uint32_t timeout_ms)
{
    meter_snapshot_t state;
    meter_state_snapshot(&state);
    if(ready_||receiver_ticket_||writer_ticket_||!state.write_allowed||std::strcmp(state.storage_state,"READY"))return false;
    if(pulse_counter_pause_for_restart(kPauseMs,&receiver_ticket_)!=ESP_OK)return false;
    pulse_counter_snapshot_t capture;
    pulse_counter_snapshot(&capture);cutoff_us_=capture.restart_cutoff_us;
    if(meter_storage_checkpoint_for_restart(timeout_ms,&record_,&writer_ticket_)!=ESP_OK){cancel();return false;}
    return true;
}

bool RestartCheckpoint::prepare(const char* reason)
{
    if(metadata_fault_.load()||!reason||(std::strcmp(reason,"ota")&&std::strcmp(reason,"forward")))return false;
    if(!capture_and_save(kSaveMs))return false;
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> json(cJSON_CreateObject(),cJSON_Delete);
    if(!json){cancel();return false;}
    bool complete=cJSON_AddNumberToObject(json.get(),"schema_version",1)&&
        cJSON_AddStringToObject(json.get(),"boot_id",meter_boot_id())&&
        cJSON_AddStringToObject(json.get(),"counter_epoch",record_.counter_epoch)&&
        number(json.get(),"pulse_total",record_.pulse_total)&&number(json.get(),"generation",record_.generation)&&
        number(json.get(),"cutoff_uptime_us",cutoff_us_>0 ? static_cast<uint64_t>(cutoff_us_) : 0)&&
        cJSON_AddStringToObject(json.get(),"reason",reason);
    if(!complete){cancel();return false;}
    char text[kMaxBytes];
    if(!cJSON_PrintPreallocated(json.get(),text,sizeof(text),false)){cancel();return false;}
    const std::vector<uint8_t> bytes(text,text+std::strlen(text));
    std::vector<uint8_t> verified;
    if(storage_.put(kKey,bytes)!=device_storage::Result::Ok||
        storage_.get(kKey,&verified)!=device_storage::Result::Ok||verified!=bytes){
        metadata_fault_.store(true);cancel();return false;
    }
    ready_=true;
    return true;
}

bool RestartCheckpoint::prepare_rollback()
{
    if(!capture_and_save(kRollbackSaveMs))return false;
    ready_=true;
    return true;
}

void RestartCheckpoint::cancel()
{
    if(receiver_ticket_)pulse_counter_resume_after_failed_restart(receiver_ticket_);
    if(writer_ticket_)meter_storage_cancel_restart(writer_ticket_);
    receiver_ticket_=writer_ticket_=0;ready_=false;
}

std::string RestartCheckpoint::last_json()
{
    std::vector<uint8_t> bytes;
    if(storage_.get(kKey,&bytes)!=device_storage::Result::Ok||bytes.empty()||bytes.size()>kMaxBytes)return "null";
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> json(cJSON_ParseWithLength(reinterpret_cast<const char*>(bytes.data()),bytes.size()),cJSON_Delete);
    if(!json||!cJSON_IsObject(json.get())||cJSON_GetArraySize(json.get())!=7)return "null";
    const auto* version=cJSON_GetObjectItemCaseSensitive(json.get(),"schema_version");
    if(!cJSON_IsNumber(version)||version->valuedouble!=1||
        !valid_id(cJSON_GetObjectItemCaseSensitive(json.get(),"boot_id"))||
        !valid_id(cJSON_GetObjectItemCaseSensitive(json.get(),"counter_epoch")))return "null";
    for(const char* key:{"pulse_total","generation","cutoff_uptime_us"}){
        const auto* value=cJSON_GetObjectItemCaseSensitive(json.get(),key);uint64_t parsed;
        if(!cJSON_IsString(value)||!meter_parse_u64(value->valuestring,&parsed))return "null";
    }
    const auto* reason=cJSON_GetObjectItemCaseSensitive(json.get(),"reason");
    if(!cJSON_IsString(reason)||(std::strcmp(reason->valuestring,"ota")&&std::strcmp(reason->valuestring,"forward")))return "null";
    std::unique_ptr<char,decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json.get()),cJSON_free);
    return text ? text.get() : "null";
}
}
