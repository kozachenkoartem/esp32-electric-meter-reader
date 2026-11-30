#include <assert.h>
#include <setjmp.h>
#include <string.h>
#include "device_network.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"

const char test_wifi_event[] = "wifi";
const char test_ip_event[] = "ip";
static esp_event_handler_t wifi_handler, ip_handler;
static void (*worker)(void *);
static unsigned calls, steps, limit;
static int64_t clock_us;
static jmp_buf stop;
int64_t esp_timer_get_time(void) { return clock_us; }
esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_err_t esp_event_handler_register(esp_event_base_t base,int32_t id,esp_event_handler_t fn,void *arg) { (void)id;(void)arg;if(base==WIFI_EVENT)wifi_handler=fn;else ip_handler=fn;return ESP_OK; }
esp_err_t esp_netif_init(void) { return ESP_OK; }
void *esp_netif_create_default_wifi_sta(void) { return (void *)1; }
char *esp_ip4addr_ntoa(const esp_ip4_addr_t *addr,char *buf,int size) { (void)addr;strlcpy(buf,"192.0.2.5",size);return buf; }
esp_err_t esp_wifi_init(const wifi_init_config_t *config) { (void)config;return ESP_OK; }
esp_err_t esp_wifi_set_storage(int value) { (void)value;return ESP_OK; }
esp_err_t esp_wifi_set_mode(int value) { (void)value;return ESP_OK; }
esp_err_t esp_wifi_set_config(int iface,const wifi_config_t *config) { (void)iface;assert(!memcmp(config->sta.ssid,"unit-network",12));return ESP_OK; }
esp_err_t esp_wifi_start(void) { return ESP_OK; }
esp_err_t esp_wifi_stop(void) { wifi_handler(NULL,WIFI_EVENT,WIFI_EVENT_STA_STOP,NULL);return ESP_OK; }
esp_err_t esp_wifi_connect(void) { ++calls;return ESP_OK; }
esp_err_t esp_wifi_disconnect(void) { return ESP_OK; }
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap) { ap->rssi=-42;return ESP_OK; }
esp_err_t esp_wifi_set_max_tx_power(int power) { (void)power;return ESP_OK; }
void esp_sntp_setoperatingmode(int value) { (void)value; }
void esp_sntp_setservername(int index,const char *name) { (void)index;(void)name; }
void esp_sntp_init(void) {}
int xTaskCreate(void (*entry)(void *),const char *name,unsigned stack,void *arg,unsigned priority,void *handle) { (void)name;(void)stack;(void)arg;(void)priority;(void)handle;worker=entry;return 1; }
void vTaskDelay(unsigned ticks) { clock_us += (int64_t)ticks*1000;if(++steps>=limit)longjmp(stop,1); }
static void run(unsigned count) { steps=0;limit=count;if(!setjmp(stop))worker(NULL); }
int main(void)
{
    assert(device_network_start()==ESP_OK);
    run(3);
    assert(calls==0);
    wifi_handler(NULL,WIFI_EVENT,WIFI_EVENT_STA_START,NULL);
    run(1);
    assert(calls==1);
    run(3);
    assert(calls==1);
    ip_event_got_ip_t ip={0};
    ip_handler(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    run(1);
    device_network_snapshot_t state;
    device_network_snapshot(&state);
    assert(state.connected && !state.connecting && !strcmp(state.ip,"192.0.2.5"));
    assert(device_network_test_pause(true)==ESP_OK);
    run(2);
    assert(calls==1);
    assert(device_network_test_pause(false)==ESP_OK);
    run(2);
    assert(calls==1);
    wifi_handler(NULL,WIFI_EVENT,WIFI_EVENT_STA_START,NULL);
    run(1);
    assert(calls==2);
    return 0;
}
