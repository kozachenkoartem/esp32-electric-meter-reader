extern "C" {
#include "meter_status.h"
#include "meter_state.h"
#include "meter_network.h"
#include "pulse_counter.h"
#include "bench_generator.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
}
#include "cJSON.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {
meter_snapshot_t meter;
pulse_counter_snapshot_t pulses;
meter_network_snapshot_t network;
bench_snapshot_t bench;
template<size_t N> void fill(char (&value)[N],char character) { memset(value,character,N-1);value[N-1]=0; }
const char* text(cJSON* object,const char* key) { const auto* item=cJSON_GetObjectItemCaseSensitive(object,key);assert(cJSON_IsString(item));return item->valuestring; }
void transport(meter_transport_snapshot_t* out) {
    *out={};out->configured=true;out->connected=true;
    out->errors=out->acknowledgements=out->dropped=out->connection_seq=UINT64_MAX;
    out->last_publish_us=out->last_ack_us=1;out->pending=std::numeric_limits<unsigned>::max();
    out->reconnects=out->enqueued=out->serialization_errors=out->ack_timeouts=out->notice_overflows=UINT64_MAX;
    out->connection_timeouts=out->teardown_errors=out->enqueue_stalls=UINT64_MAX;
    out->connect_events=out->disconnect_events=out->mqtt_error_events=out->start_errors=out->enqueue_errors=out->outbox_full=UINT64_MAX;
    out->last_error_known=out->outbox_known=true;out->last_error_type=2;out->last_error_code=INT32_MAX;out->outbox_bytes=INT32_MAX;
}
void web(meter_web_snapshot_t* out) { out->available=true;fill(out->certificate_sha256,'a'); }
}
extern "C" void meter_state_snapshot(meter_snapshot_t* out) { *out=meter; }
extern "C" void meter_state_integrity_fault() { meter.record.integrity_flags|=4;meter.absolute_valid=false; }
extern "C" void pulse_counter_snapshot(pulse_counter_snapshot_t* out) { *out=pulses; }
extern "C" void meter_network_snapshot(meter_network_snapshot_t* out) { *out=network; }
extern "C" void bench_generator_snapshot(bench_snapshot_t* out) { *out=bench; }
extern "C" int64_t esp_timer_get_time() { return 1000000; }
extern "C" void esp_fill_random(void* out,size_t size) { memset(out,7,size); }
extern "C" const char* esp_err_to_name(esp_err_t) { return "ESP_OK"; }
extern "C" const esp_app_desc_t* esp_app_get_description() { static const esp_app_desc_t value{"0.1.0-test",{}};return &value; }
extern "C" esp_reset_reason_t esp_reset_reason() { return ESP_RST_POWERON; }
extern "C" size_t esp_get_free_heap_size() { return 123456; }
extern "C" size_t esp_get_minimum_free_heap_size() { return 65432; }
extern "C" size_t heap_caps_get_largest_free_block(unsigned) { return 55555; }

int main()
{
    assert(!strcmp(meter_topic_prefix(),CONFIG_METER_MQTT_TOPIC_PREFIX));
    fill(meter.record.device_id,'d');fill(meter.record.meter_id,'m');fill(meter.record.counter_epoch,'c');
    meter.record.pulse_total=meter.record.current_mwh=UINT64_MAX;
    meter.record.impulses_per_kwh=1000000;
    meter.absolute_valid=true;
    strcpy(meter.storage_state,"READY");
    meter.saved_pulses=meter.saved_generation=meter.save_count=meter.storage_errors=UINT64_MAX;
    meter.nvs_erases=meter.overlapped_erases=meter.generated_during_erases=meter.captured_during_erases=UINT64_MAX;
    meter.last_flash_duration_us=meter.max_erase_duration_us=INT64_MAX;
    meter.last_pulse_us=900000;meter.last_interval_us=10000;
    pulses.accepted=pulses.falling=pulses.rising=pulses.repeats=pulses.rejected=pulses.captured_edges=UINT64_MAX;
    pulses.queue_overflows=pulses.timestamp_errors=pulses.level_mismatches=UINT64_MAX;
    pulses.queue_high_water=512;
    network.connected=network.configured=true;network.rssi=-55;
    network.power_save_known=true;network.power_save=METER_WIFI_PS_NONE;
    network.connect_calls=42;network.ip_reconnections=3;network.raw_disconnects=4;
    fill(network.ssid,'s');network.ssid[3]='"';network.ssid[4]='\\';
    strcpy(network.ip,"192.0.2.5");fill(network.hostname,'h');
    network.reconnects=network.errors=UINT64_MAX;
    bench.generated=bench.matched=bench.missing=bench.extra=bench.dark_pulses=UINT64_MAX;
    bench.rate_millihz=20000;bench.width_us=20000;bench.completed_series=12;
    meter_status_init();meter_status_transport(transport);meter_status_web(web);
    char buffer[METER_STATUS_RESPONSE_BYTES];
    assert(meter_status_json("status",UINT64_MAX,UINT64_MAX,buffer,sizeof(buffer)));
    std::printf("Maximum status fixture: %zu / %zu bytes\n",strlen(buffer),sizeof(buffer));
    auto* root=cJSON_Parse(buffer);assert(root);
    assert(strcmp(text(root,"pulse_total"),"18446744073709551615")==0);
    assert(strcmp(text(root,"energy_mwh"),"18446744073709551615")==0);
    assert(strcmp(text(root,"energy_kwh"),"18446744073709.551615")==0);
    assert(strcmp(text(root,"sequence"),"18446744073709551615")==0);
    auto* wifi=cJSON_GetObjectItemCaseSensitive(root,"wifi");assert(strcmp(text(wifi,"ssid"),network.ssid)==0);
    assert(!strcmp(text(wifi,"power_save"),"none"));
    assert(!strcmp(text(wifi,"connect_calls"),"42"));
    assert(!strcmp(text(wifi,"successful_reconnections"),"3"));
    assert(!strcmp(text(wifi,"raw_disconnect_events"),"4"));
    auto* system=cJSON_GetObjectItemCaseSensitive(root,"system");
    assert(cJSON_GetObjectItemCaseSensitive(system,"largest_free_block")->valueint==55555);
    auto* mqtt=cJSON_GetObjectItemCaseSensitive(root,"mqtt");
    assert(!strcmp(text(mqtt,"last_ack_age_ms"),"999"));
    auto* web_info=cJSON_GetObjectItemCaseSensitive(root,"web");assert(strcmp(text(web_info,"scheme"),"https")==0);
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"observed_at")));
    assert(!strstr(buffer,"password")&&!strstr(buffer,"private_key")&&!strstr(buffer,"verifier"));
    cJSON_Delete(root);
    assert(!meter_status_json("status",1,1,buffer,16));
    meter.record.record_version=METER_RECORD_VERSION_CORRECTION;
    meter.record.correction.revision=UINT64_MAX;
    meter.record.correction.boot_sequence=UINT64_MAX;
    assert(meter_status_json("power",1,1,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root&&!cJSON_GetObjectItemCaseSensitive(root,"web"));
    assert(strcmp(text(root,"correction_revision"),"18446744073709551615")==0);
    assert(strcmp(text(root,"correction_boot_sequence"),"18446744073709551615")==0);cJSON_Delete(root);
    auto& receipt=meter.record.correction;
    receipt.kind=METER_CORRECTION_READING;receipt.previous_valid=true;receipt.previous_mwh=UINT64_MAX;
    receipt.requested_mwh=0;receipt.previous_k=1600;receipt.requested_k=1000000;
    receipt.cutoff_uptime_us=UINT64_MAX;receipt.timestamp_valid=false;receipt.pending=false;
    fill(receipt.operation_id,'a');fill(receipt.previous_epoch,'b');fill(receipt.origin_boot_id,'c');
    assert(meter_status_json("state",1,1,buffer,4096));
    root=cJSON_Parse(buffer);assert(root);
    auto* correction=cJSON_GetObjectItemCaseSensitive(root,"correction");assert(cJSON_IsObject(correction));
    assert(strcmp(text(correction,"outcome"),"completed")==0);
    assert(strcmp(text(correction,"previous_mwh"),"18446744073709551615")==0);
    assert(strcmp(text(correction,"requested_mwh"),"0")==0);
    assert(strcmp(text(correction,"cutoff_uptime_us"),"18446744073709551615")==0);
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(correction,"timestamp_ms")));
    cJSON_Delete(root);
    meter.record.integrity_flags=METER_INTEGRITY_CORRECTION_UNCERTAIN;
    assert(meter_status_json("state",1,1,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root);correction=cJSON_GetObjectItemCaseSensitive(root,"correction");
    assert(strcmp(text(correction,"outcome"),"uncertain")==0);cJSON_Delete(root);
    meter.record.integrity_flags=0;
    receipt.pending=true;
    assert(meter_status_json("state",1,1,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root&&!cJSON_GetObjectItemCaseSensitive(root,"correction"));cJSON_Delete(root);
    assert(meter_diagnostics_json(17, 25, buffer, sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root);
    assert(!strcmp(text(root,"kind"),"heartbeat"));
    assert(!strcmp(text(root,"sequence"),"25"));
    wifi=cJSON_GetObjectItemCaseSensitive(root,"wifi");
    assert(!strcmp(text(wifi,"reconnects"),"18446744073709551615"));
    assert(!strcmp(text(wifi,"successful_reconnections"),"3"));
    assert(!strcmp(text(wifi,"disconnect_events"),"4"));
    assert(!strcmp(text(wifi,"power_save"),"none"));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"observed_at")));
    assert(!strstr(buffer,network.ssid));
    assert(!strstr(buffer,network.ip));
    auto* sensor=cJSON_GetObjectItemCaseSensitive(root,"sensor");assert(cJSON_IsObject(sensor));
    assert(!strcmp(text(sensor,"pulse_total"),"18446744073709551615"));
    assert(!strcmp(text(sensor,"storage_state"),"READY"));
    cJSON_Delete(root);
    assert(!meter_diagnostics_json(17,25,buffer,16));
    pulses.integrity_fault=true;
    assert(meter_diagnostics_json(17,26,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root);
    sensor=cJSON_GetObjectItemCaseSensitive(root,"sensor");assert(cJSON_IsObject(sensor));
    assert(!strcmp(text(sensor,"status"),"invalid"));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(sensor,"energy_mwh")));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(sensor,"power_w")));
    cJSON_Delete(root);
    pulses.integrity_fault=false;receipt.pending=false;
    uint64_t* const counts[]={&network.raw_events,&network.queued_events,&network.queue_overflows,&network.discarded_events,
        &network.processed_events,&network.raw_disconnects,&network.processed_disconnects,&network.link_losses,
        &network.other_disconnects,&network.disconnect_boundaries,&network.ignored_disconnects,&network.connect_calls,
        &network.connect_failures,&network.configuration_failures,&network.initial_connections,&network.ip_reconnections,
        &network.ip_updates,&network.reason_4,&network.reason_200,&network.reason_2,&network.reason_8,&network.reason_other,
        &network.lost_ip_events,&network.lost_ip_query_errors,&network.lost_ip_reconciliations};
    for (auto* count:counts) *count=UINT64_MAX;
    assert(meter_status_json("status",UINT64_MAX,UINT64_MAX,buffer,sizeof(buffer)));
    assert(meter_status_json("state",UINT64_MAX,UINT64_MAX,buffer,4096));
    assert(meter_diagnostics_json(UINT64_MAX,UINT64_MAX,buffer,4096));
    pulses.integrity_fault=true;
    assert(meter_status_json("status",1,1,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root);
    assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root,"absolute_valid")));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"energy_mwh")));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"power_w")));
    cJSON_Delete(root);
    meter={};pulses={};meter.record.impulses_per_kwh=1600;
    strcpy(meter.storage_state,"UNCOMMISSIONED");
    assert(meter_status_json("state",1,1,buffer,sizeof(buffer)));
    root=cJSON_Parse(buffer);assert(root);
    assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root,"absolute_valid")));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"energy_mwh")));
    assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root,"energy_kwh")));
    assert(!strcmp(text(cJSON_GetObjectItemCaseSensitive(root,"storage"),"state"),"UNCOMMISSIONED"));
    cJSON_Delete(root);
}
