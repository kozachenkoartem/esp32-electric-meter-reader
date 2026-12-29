#include "meter_telemetry.h"
#include "meter_status.h"
#include "meter_network.h"
#include "mqtt_client.h"
#include "freertos/queue.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static int64_t now_us;
static jmp_buf done;
static void (*task)(void *);
static void (*event_handler)(void *,esp_event_base_t,int32_t,void *);
static unsigned char pending_notices[32][32];
static unsigned notice_size;
static int notice_read, notice_write, next_id;
static int heartbeat_count, state_count, heartbeat_times[8];
static uint64_t heartbeat_sequences[8];
static void *handler_arg, *previous_arg;
static int starts, stale_step, stale_message_id;
static int64_t start_times[16];
static unsigned task_stack;
static bool flap_sent;
static bool late_disconnect_sent;
static int stops, destroys;
static int live_clients, maximum_live_clients;
static int fail_first_heartbeat;
static const char *scenario="normal";
static meter_transport_reader_t read_transport;

int64_t esp_timer_get_time(void) { return now_us; }
int xTaskCreate(void (*fn)(void *),const char *name,unsigned stack,void *arg,unsigned priority,void *handle)
{ (void)name;(void)arg;(void)priority;(void)handle;task_stack=stack;task=fn;return 1; }
void vTaskDelay(unsigned ms) {
    now_us+=(int64_t)ms*1000;
    if (!strcmp(scenario,"connected_boundary") && !late_disconnect_sent && now_us>=30000000) {
        late_disconnect_sent=true;event_handler(handler_arg,NULL,MQTT_EVENT_CONNECTED,NULL);
    }
    if (!strcmp(scenario,"terminal_boundary") && starts==1 && !late_disconnect_sent && now_us>=30000000) {
        late_disconnect_sent=true;event_handler(handler_arg,NULL,MQTT_EVENT_DISCONNECTED,NULL);
    }
    if (!strcmp(scenario,"late_disconnect") && !late_disconnect_sent && now_us>=70000000) {
        late_disconnect_sent=true;event_handler(handler_arg,NULL,MQTT_EVENT_DISCONNECTED,NULL);
    }
    if (!strcmp(scenario,"mqtt_flap") && starts>0 && !flap_sent && now_us-start_times[starts<16 ? starts-1 : 15]>=1000000) {
        flap_sent=true;event_handler(handler_arg,NULL,MQTT_EVENT_DISCONNECTED,NULL);
    }
    if (stale_step==1) stale_step=2;
    else if (stale_step==2) {
        meter_transport_snapshot_t state={0};read_transport(&state);
        assert(state.pending==4);
        esp_mqtt_event_t event={.msg_id=stale_message_id};
        event_handler(handler_arg,NULL,MQTT_EVENT_PUBLISHED,&event);
        stale_step=3;
    }
    if (now_us>=(!strcmp(scenario,"soak") ? INT64_C(63000000000) : INT64_C(175000000))) longjmp(done,1);
}
QueueHandle_t xQueueCreate(unsigned length,unsigned size) { (void)length;assert(size<=32);notice_size=size;return (void *)1; }
int xQueueSend(QueueHandle_t queue,const void *value,unsigned timeout)
{ (void)queue;(void)timeout;int capacity=!strcmp(scenario,"overflow") ? 2 : 32;if(notice_write-notice_read>=capacity)return 0;memcpy(pending_notices[notice_write++%32],value,notice_size);return 1; }
int xQueueReceive(QueueHandle_t queue,void *value,unsigned timeout)
{ (void)queue;(void)timeout;if(notice_read==notice_write)return 0;memcpy(value,pending_notices[notice_read++%32],notice_size);return 1; }
void xQueueReset(QueueHandle_t queue) { (void)queue;notice_read=notice_write=0; }
void meter_network_snapshot(meter_network_snapshot_t *s) { memset(s,0,sizeof(*s));s->connected=!strcmp(scenario,"soak") ? (now_us/1000000)%62<61 : !strcmp(scenario,"no_connect") || !strcmp(scenario,"mqtt_flap") || !strcmp(scenario,"late_disconnect") || !strcmp(scenario,"terminal_boundary") || !strcmp(scenario,"connected_boundary") || now_us<70000000 || now_us>=110000000; }
const char *meter_topic_prefix(void) {
    if (!strcmp(scenario,"prefix_empty")) return "";
    if (!strcmp(scenario,"prefix_wildcard")) return "meter/+";
    if (!strcmp(scenario,"prefix_hash")) return "meter/#";
    if (!strcmp(scenario,"prefix_leading_slash")) return "/meter";
    if (!strcmp(scenario,"prefix_trailing_slash")) return "meter/";
    if (!strcmp(scenario,"prefix_too_long")) return "01234567890123456789012345678901234567890123456789012345678901234";
    if (!strcmp(scenario,"prefix_maximum")) return "0123456789012345678901234567890123456789012345678901234567890123";
    return "custom/site/meter";
}
const char *meter_mode(void) { return "production"; }
const char *meter_boot_id(void) { return "boot"; }
void meter_status_transport(meter_transport_reader_t reader) { read_transport=reader; }
bool meter_status_json(const char *kind,uint64_t conn,uint64_t seq,char *out,size_t size)
{ (void)conn;(void)seq;snprintf(out,size,"%s",kind);return true; }
bool meter_diagnostics_json(uint64_t conn,uint64_t seq,char *out,size_t size)
{ (void)conn;if(fail_first_heartbeat && seq==1)return false;if(heartbeat_count<8)heartbeat_sequences[heartbeat_count]=seq;snprintf(out,size,"heartbeat");return true; }
esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config) {
    char expected[168];snprintf(expected,sizeof(expected),"%s/meter-main/availability",meter_topic_prefix());
    assert(!strcmp(config->session.last_will.topic,expected));
    ++live_clients;if(live_clients>maximum_live_clients)maximum_live_clients=live_clients;return (void *)2;
}
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t c,int event,void (*fn)(void *,esp_event_base_t,int32_t,void *),void *arg)
{ (void)c;(void)event;previous_arg=handler_arg;handler_arg=arg;event_handler=fn;return ESP_OK; }
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t c) {
    (void)c;if(starts<16)start_times[starts]=now_us;++starts;next_id=0;flap_sent=false;
    if(!strcmp(scenario,"start_destroy_failure"))return 1;
    if(strcmp(scenario,"no_connect") && strcmp(scenario,"connected_boundary") && (strcmp(scenario,"terminal_boundary") || starts>1))event_handler(handler_arg,NULL,MQTT_EVENT_CONNECTED,NULL);
    if(starts==1 && !strcmp(scenario,"error_event")) {
        esp_mqtt_error_codes_t error={.error_type=MQTT_ERROR_TYPE_TCP_TRANSPORT,.esp_transport_sock_errno=104};
        esp_mqtt_event_t event={.error_handle=&error};event_handler(handler_arg,NULL,MQTT_EVENT_ERROR,&event);
    }
    return ESP_OK;
}
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t c) { (void)c;++stops;return !strcmp(scenario,"stop_failure") ? 1 : ESP_OK; }
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t c) { (void)c;++destroys;if(!strcmp(scenario,"start_destroy_failure"))return 1;--live_clients;return ESP_OK; }
int esp_mqtt_client_get_outbox_size(esp_mqtt_client_handle_t c) { (void)c;return 0; }
int esp_mqtt_client_enqueue(esp_mqtt_client_handle_t c,const char *topic,const char *payload,int len,int qos,bool retain,bool store)
{
    (void)c;(void)payload;(void)len;assert(qos==1&&store);
    char expected[144];snprintf(expected,sizeof(expected),"%s/meter-main/",meter_topic_prefix());
    assert(!strncmp(topic,expected,strlen(expected)));
    if(starts==1 && !strcmp(scenario,"enqueue_stall"))return -1;
    if(starts==1 && strstr(topic,"/heartbeat") && !strcmp(scenario,"enqueue_failure")) return -1;
    if(strstr(topic,"/heartbeat")){assert(!retain);if(heartbeat_count<8)heartbeat_times[heartbeat_count]=now_us/1000;++heartbeat_count;}
    if(strstr(topic,"/state")){assert(retain);++state_count;}
    esp_mqtt_event_t event={.msg_id=++next_id};
    if(starts==1 && strstr(topic,"/heartbeat") && !strcmp(scenario,"timeout")) return event.msg_id;
    if(starts==2 && strstr(topic,"/heartbeat") && !stale_step && (!strcmp(scenario,"normal") || fail_first_heartbeat)){stale_message_id=event.msg_id;stale_step=1;event_handler(previous_arg,NULL,MQTT_EVENT_PUBLISHED,&event);}
    else event_handler(handler_arg,NULL,MQTT_EVENT_PUBLISHED,&event);
    return event.msg_id;
}
int main(int argc,char **argv)
{
    scenario=argc>1 ? argv[1] : "normal";fail_first_heartbeat=!strcmp(scenario,"encode_failure");
    if (!strncmp(scenario,"prefix_",7) && strcmp(scenario,"prefix_maximum")) {
        assert(meter_telemetry_start()==ESP_ERR_INVALID_ARG && !task && !starts);
        return 0;
    }
    assert(meter_telemetry_start()==ESP_OK && task && task_stack>=8192);
    if(!setjmp(done))task(NULL);
    if(!strcmp(scenario,"no_connect")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=2 && state.connection_timeouts>=1);return 0;}
    if(!strcmp(scenario,"soak")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=1000 && maximum_live_clients==1 && live_clients<=1 && state.pending<=8);return 0;}
    if(!strcmp(scenario,"mqtt_flap")){assert(starts>=4 && start_times[2]-start_times[1]>=2900000 && start_times[3]-start_times[2]>=4900000);return 0;}
    if(!strcmp(scenario,"late_disconnect")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=2 && state.connection_timeouts==0);return 0;}
    if(!strcmp(scenario,"terminal_boundary")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=2 && state.connection_timeouts==0 && state.disconnect_events==1);return 0;}
    if(!strcmp(scenario,"connected_boundary")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts==1 && state.connected && state.connection_timeouts==0);return 0;}
    if(!strcmp(scenario,"start_destroy_failure")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts==1 && destroys==1 && state.teardown_errors==1 && state.start_errors==1 && !state.connected);return 0;}
    if(!strcmp(scenario,"stop_failure")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts==1 && stops==1 && destroys==0 && state.teardown_errors==1 && !state.connected);return 0;}
    if(!strcmp(scenario,"enqueue_stall")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=2 && state.enqueue_stalls>=1);return 0;}
    if(!strcmp(scenario,"error_event")){meter_transport_snapshot_t state={0};read_transport(&state);assert(state.mqtt_error_events==1 && state.last_error_known && state.last_error_type==MQTT_ERROR_TYPE_TCP_TRANSPORT && state.last_error_code==104);return 0;}
    assert(state_count>=3);
    if(fail_first_heartbeat){meter_transport_snapshot_t state={0};read_transport(&state);assert(state.serialization_errors==1);return 0;}
    if(!strcmp(scenario,"enqueue_failure")){meter_transport_snapshot_t state={0};read_transport(&state);assert(state.errors>=1);return 0;}
    if(!strcmp(scenario,"timeout")){meter_transport_snapshot_t state={0};read_transport(&state);assert(starts>=2 && state.ack_timeouts>=1 && state.dropped>=1);return 0;}
    if(!strcmp(scenario,"overflow")){meter_transport_snapshot_t state={0};read_transport(&state);assert(state.notice_overflows>=1 && state.dropped>=1);assert(state.enqueued==state.acknowledgements+state.dropped+state.pending);return 0;}
    assert(heartbeat_count==4);
    assert(heartbeat_times[0]<1000 && heartbeat_times[1]>=60000 && heartbeat_times[1]<61000);
    assert(heartbeat_times[2]>=110000 && heartbeat_times[2]<111000);
    assert(heartbeat_times[3]>=170000 && heartbeat_times[3]<171000);
    for(int i=0;i<heartbeat_count;i++)assert(heartbeat_sequences[i]==(uint64_t)i+1);
    meter_transport_snapshot_t state={0};read_transport(&state);
    assert(state.connect_events==2 && state.last_connected_us>=110000000);
}
