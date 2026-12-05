#include "meter_management.h"
#include "meter_ota.h"
#include "meter_ota.hpp"
#include "meter_event_history.hpp"
#include "meter_correction_event.hpp"
#include "meter_correction_http.hpp"
#include "meter_journal_port.hpp"
#include "meter_network_status.hpp"
#include "meter_network.hpp"
#include "meter_network.h"
#include "meter_web.h"
extern "C" {
#include "meter_state.h"
#include "meter_status.h"
}
#include "device_auth/crypto.hpp"
#include "device_auth/kv_storage.hpp"
#include "device_tls/identity_esp.hpp"
#include "device_web/default_page.hpp"
#include "device_web/json.hpp"
#include "device_web/management.hpp"
#include "device_web/journal_store.hpp"
#include "esp_https_server.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include <atomic>
#include <cstring>

namespace {
constexpr auto kBodyBytes = 1024;
constexpr auto kStartupStack = 12288;
constexpr auto kHttpStack = 12288;
constexpr auto kPriority = 2;
extern const char meter_extension_start[] asm("_binary_meter_extension_js_start");
extern const char meter_extension_end[] asm("_binary_meter_extension_js_end");
std::atomic<bool> available{false};
char certificate_sha256[65];
bool started;

void web_snapshot(meter_web_snapshot_t* out)
{
    out->available=available.load(std::memory_order_acquire);
    if(out->available)std::memcpy(out->certificate_sha256,certificate_sha256,sizeof(certificate_sha256));
}

class Application final : public device_web::NetworkPort, public device_web::ManagementPort, public device_web::TimePort {
public:
    explicit Application(device_network::NetworkOwner& network) : network_(network) {}
    std::string maintenance_json() override { return "{\"enabled\":false}"; }
    bool maintenance_allowed(httpd_req_t*) override { return false; }
    uint32_t reserve(device_network::NetworkOperation operation,const device_network::WifiCredentials& credentials,const std::string& password) override {
        return network_.reserve(operation,credentials,password);
    }
    void finish_response(uint32_t id,bool sent) override { network_.finish_response(id,sent); }
    void report(bool) override {}
    std::string status_json() override {
        const auto snapshot=network_.snapshot();
        const auto& status=snapshot.status;
        meter_snapshot_t meter;
        meter_state_snapshot(&meter);
        meter_network_snapshot_t signal;
        meter_network_snapshot(&signal);
        const bool signal_valid=status.connected&&signal.connected&&signal.rssi<0&&status.ssid==signal.ssid;
        return "{\"state\":"+device_web::json_quote(status.state)+",\"message\":"+device_web::json_quote(meter::network_message(status,signal_valid,signal.rssi))+
            ",\"rssi_dbm\":"+(signal_valid ? std::to_string(signal.rssi) : "null")+
            ",\"sta_ip\":"+device_web::json_quote(status.sta_ip)+",\"ssid\":"+device_web::json_quote(status.ssid)+
            ",\"hostname\":"+device_web::json_quote(snapshot.hostname)+",\"ap_ip\":"+
            device_web::json_quote(status.ap_active ? device_network::NetworkOwner::kApAddress : "")+
            ",\"ap_ssid\":"+device_web::json_quote(snapshot.ap_ssid)+",\"ap_active\":"+(status.ap_active ? "true" : "false")+
            meter::network_status_fields(status)+
            ",\"network_command\":{\"id\":"+std::to_string(snapshot.command_id)+",\"result\":"+device_web::json_quote(snapshot.command_result)+
            "},\"audit\":{\"dropped\":"+std::to_string(meter_event_dropped())+",\"failed\":"+
            std::to_string(meter_event_failed()+(meter_event_history_ready() ? 0U : 1U)+(meter_correction_recovery_failed() ? 1U : 0U))+"},\"meter\":{\"diagnostics\":\"/meter\",\"mode\":"+device_web::json_quote(meter_mode())+
            ",\"storage\":"+device_web::json_quote(meter.storage_state)+",\"absolute_valid\":"+(meter.absolute_valid ? "true}" : "false}")+"}";
    }
    std::string ota_status_json() override { return meter_ota_status_json(); }
    std::string time_status_json() override {
        const auto status=meter_time_status();
        return "{\"server\":"+device_web::json_quote(status.server)+
            ",\"available\":"+(status.available ? "true" : "false")+
            ",\"synchronized\":"+(status.synchronized ? "true" : "false")+
            ",\"settings_error\":"+(status.settings_error ? "true" : "false")+
            ",\"attempt_age_ms\":"+std::to_string(status.attempt_age_ms)+
            ",\"utc_ms\":"+(status.utc_ms ? std::to_string(*status.utc_ms) : "null")+
            ",\"last_sync_age_ms\":"+(status.last_sync_age_ms ? std::to_string(*status.last_sync_age_ms) : "null")+"}";
    }
    device_web::TimeSaveResult set_time_server(const std::string& server) override {
        switch(meter_time_set_server(server)) {
        case MeterTimeResult::Ok:return device_web::TimeSaveResult::Ok;
        case MeterTimeResult::Invalid:return device_web::TimeSaveResult::Invalid;
        case MeterTimeResult::Busy:return device_web::TimeSaveResult::Busy;
        case MeterTimeResult::Failed:return device_web::TimeSaveResult::Failed;
        }
        return device_web::TimeSaveResult::Failed;
    }
    bool confirm_baseline() override { return meter_ota_confirm_baseline(); }
    std::unique_ptr<device_web::OtaPort> create_ota_port() override { return meter_ota_port(); }
    uint64_t now_ms() override { return esp_timer_get_time()/1000; }
private:
    device_network::NetworkOwner& network_;
};

struct Context {
    device_storage::KeyValueStore& storage=meter_config_store();
    device_auth::KvCredentialStorage credentials{storage,"admin_auth"};
    device_auth::StorageFaultLatch auth_latch;
    device_auth::AuthService auth{credentials,auth_latch,CONFIG_METER_ADMIN_USERNAME};
    device_tls::StorageFaultLatch tls_latch;
    device_tls::EspBackend tls_backend;
    device_tls::Identity identity{tls_backend,tls_latch};
    Application application{meter_network_owner()};
    device_web::AuthHttp auth_http{auth,{"__Host-meter_session",kBodyBytes,kBodyBytes}};
    device_web::NetworkHttp network_http{auth_http,application,{kBodyBytes,kBodyBytes}};
    device_web::JournalStorePort journal_store{meter_event_store()};
    meter::JournalPort journal{journal_store,meter_event_history_ready};
    device_web::Management management{auth_http,network_http,application,
        {device_web::default_page(),kBodyBytes,meter_ota_upload_config(),device_web::default_stylesheet(),&journal,
         {meter::kReadingCorrectionEvent,meter::kFactorChangeEvent,meter::kCommissionEvent,meter::kUncertainCorrectionEvent},
         {meter_extension_start,static_cast<size_t>(meter_extension_end-meter_extension_start-1)},&application}};
    httpd_handle_t server=nullptr;
};

esp_err_t correction_handler(httpd_req_t* request)
{
    if(!request||!request->user_ctx)return ESP_FAIL;
    auto& ctx=*static_cast<Context*>(request->user_ctx);
    meter_snapshot_t state;meter_state_snapshot(&state);
    return meter::handle_correction(request,ctx.auth_http,ctx.application.now_ms(),state,meter_correction_submit);
}

esp_err_t authorize_meter(httpd_req_t* request,void* context)
{
    auto& ctx=*static_cast<Context*>(context);
    const auto access=ctx.auth_http.authorize(request,false,false,ctx.application.now_ms());
    if(access==device_auth::AuthResult::Ok)return ESP_OK;
    ctx.auth_http.reject_access(request,access);
    return ESP_ERR_INVALID_STATE;
}

void management_task(void*)
{
    static Context ctx;
    bool initialized=ctx.auth.initialize(CONFIG_METER_BOOTSTRAP_PASSWORD,true)==device_auth::AuthResult::Ok;
    if(initialized)initialized=ctx.identity.initialize(ctx.storage,
        {"tls_identity",std::string(CONFIG_METER_HOSTNAME)+".local","Electric Meter"});
    if(!initialized){meter_ota_fail();ESP_LOGE("meter_management","Credentials or TLS identity unavailable");vTaskDelete(nullptr);return;}
    meter_ota_ready(METER_OTA_AUTH);
    mbedtls_x509_crt certificate;
    mbedtls_x509_crt_init(&certificate);
    unsigned char digest[32];
    int certificate_error=mbedtls_x509_crt_parse(&certificate,ctx.identity.certificate().data(),ctx.identity.certificate().size());
    if(!certificate_error)certificate_error=mbedtls_sha256(certificate.raw.p,certificate.raw.len,digest,0);
    mbedtls_x509_crt_free(&certificate);
    if(certificate_error){meter_ota_fail();ESP_LOGE("meter_management","Certificate fingerprint unavailable");vTaskDelete(nullptr);return;}
    constexpr char kHex[]="0123456789abcdef";
    for(unsigned i=0;i<sizeof(digest);++i){certificate_sha256[i*2]=kHex[digest[i]>>4];certificate_sha256[i*2+1]=kHex[digest[i]&15];}
    httpd_ssl_config_t config=HTTPD_SSL_CONFIG_DEFAULT();
    config.httpd.max_uri_handlers=device_web::Management::kRouteCount+meter_web_route_count()+2;
    config.httpd.max_open_sockets=2;
    config.httpd.max_resp_headers=12;
    config.httpd.stack_size=kHttpStack;
    config.httpd.recv_wait_timeout=1;
    config.httpd.send_wait_timeout=1;
    config.tls_handshake_timeout_ms=5000;
    config.servercert=ctx.identity.certificate().data();
    config.servercert_len=ctx.identity.certificate().size();
    config.prvtkey_pem=ctx.identity.private_key().data();
    config.prvtkey_len=ctx.identity.private_key().size();
    esp_err_t error=httpd_ssl_start(&ctx.server,&config);
    if(error==ESP_OK)error=ctx.management.register_routes(ctx.server);
    if(error==ESP_OK)error=meter_web_register(ctx.server,authorize_meter,&ctx);
    const httpd_uri_t prepare_route={.uri="/api/meter/correction/prepare",.method=HTTP_POST,.handler=correction_handler,.user_ctx=&ctx};
    const httpd_uri_t submit_route={.uri="/api/meter/correction",.method=HTTP_POST,.handler=correction_handler,.user_ctx=&ctx};
    if(error==ESP_OK)error=httpd_register_uri_handler(ctx.server,&prepare_route);
    if(error==ESP_OK)error=httpd_register_uri_handler(ctx.server,&submit_route);
    if(error!=ESP_OK){
        meter_ota_fail();
        if(ctx.server)httpd_ssl_stop(ctx.server);
        ctx.server=nullptr;
        ESP_LOGE("meter_management","HTTPS startup failed: %s",esp_err_to_name(error));
    }else{
        available.store(true,std::memory_order_release);
        meter_ota_ready(METER_OTA_WEB);
        ESP_LOGI("meter_management","HTTPS management ready; diagnostics /meter");
        ESP_LOGI("meter_management","Certificate SHA256: %s",certificate_sha256);
    }
    vTaskDelete(nullptr);
}
}

extern "C" esp_err_t meter_management_initialize_entropy()
{
    return device_auth::crypto::initialize_entropy_before_radio() ? ESP_OK : ESP_FAIL;
}

extern "C" esp_err_t meter_management_start()
{
    if(started)return ESP_ERR_INVALID_STATE;
    started=true;
    meter_status_web(web_snapshot);
    return xTaskCreate(management_task,"meter_management",kStartupStack,nullptr,kPriority,nullptr)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
