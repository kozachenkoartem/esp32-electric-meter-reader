#include "meter_network.h"
#include "meter_network.hpp"
#include "meter_config_store.hpp"
#include "meter_network_bootstrap.hpp"
#include "device_network/persistent_settings.hpp"
#include "device_storage/nvs.hpp"
#include "device_time/sntp.hpp"
#include "device_time/server.hpp"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <cstring>
#include <atomic>
#include <mutex>
#include <vector>

namespace {
constexpr auto kReady = EventBits_t{1};
constexpr auto kStartupTimeoutMs = 5000;
constexpr auto kPollMs = 10;
constexpr auto kSnapshotUs = int64_t{200000};
constexpr auto kStackBytes = 6144;
constexpr auto kPriority = 4;
constexpr char kTimeServerKey[] = "time_server";
#if CONFIG_METER_TEST_MODE
constexpr char kNamespace[] = "meter_cfg_test";
#else
constexpr char kNamespace[] = "meter_cfg_prod";
#endif

struct Context {
    device_storage::NvsStore raw{kNamespace};
    meter::ConfigStore store{raw};
    device_network::StorageFaultLatch latch;
    device_network::PersistentSettings settings{store,latch,
        {"wifi","wifi_guard","ap_pass",CONFIG_METER_AP_PASSWORD}};
    device_network::NetworkOwner owner{settings};
    std::mutex time_mutex;
    std::mutex time_operation;
    std::string time_server;
    bool time_settings_error = false;
};
Context& context() { static Context value; return value; }
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
meter_network_snapshot_t state;
StaticEventGroup_t ready_storage;
EventGroupHandle_t ready;
esp_err_t startup_result = ESP_ERR_INVALID_STATE;
bool launched;
std::atomic<meter_network_poll_observer_t> poll_observer{nullptr};

void disconnected(void*, esp_event_base_t, int32_t, void* data)
{
    const auto* event = static_cast<const wifi_event_sta_disconnected_t*>(data);
    portENTER_CRITICAL(&lock);
    state.last_disconnect_reason = event->reason;
    state.last_disconnect_us = esp_timer_get_time();
    if (state.reconnects != UINT64_MAX) ++state.reconnects;
    portEXIT_CRITICAL(&lock);
}

void network_task(void*)
{
    auto& ctx = context();
    esp_err_t error = ctx.raw.initialize() == device_storage::Result::Ok ? ESP_OK : ESP_FAIL;
    bool configured = false;
    if (error == ESP_OK && meter::bootstrap_network_settings(ctx.settings,&configured) != device_network::SettingsResult::Ok) error = ESP_FAIL;
    device_network::NetworkConfig network_config{CONFIG_METER_HOSTNAME,CONFIG_METER_AP_SSID};
#if CONFIG_METER_WIFI_DISABLE_POWER_SAVE
    network_config.disable_power_save=true;
#endif
    if (error == ESP_OK) error = ctx.owner.start(network_config);
    if (error == ESP_OK) error = esp_event_handler_register(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,disconnected,nullptr);
    if (error == ESP_OK) {
        std::vector<uint8_t> bytes;
        const auto loaded = ctx.store.get(kTimeServerKey, &bytes);
        std::string server = loaded == device_storage::Result::NotFound ? CONFIG_METER_SNTP_SERVER : std::string(bytes.begin(), bytes.end());
        const bool valid = (loaded == device_storage::Result::Ok && device_time::valid_server(server)) ||
            (loaded == device_storage::Result::NotFound && (server.empty() || device_time::valid_server(server)));
        { std::lock_guard<std::mutex> guard(ctx.time_mutex); ctx.time_server = server; ctx.time_settings_error = !valid; }
        if (valid && !server.empty()) device_time::SntpService::instance().start(server.c_str());
    }
    portENTER_CRITICAL(&lock);
    startup_result = error;
    state.started = error == ESP_OK;
    state.configured = configured;
    if (error != ESP_OK) ++state.errors;
    portEXIT_CRITICAL(&lock);
    xEventGroupSetBits(ready,kReady);
    if (error != ESP_OK) { vTaskDelete(nullptr); return; }

    int64_t next_snapshot = 0;
    for (;;) {
        ctx.owner.poll();
        if(const auto observer=poll_observer.load(std::memory_order_acquire))observer();
        const auto now = esp_timer_get_time();
        if (now >= next_snapshot) {
            const auto view = ctx.owner.snapshot();
            const auto clock = device_time::SntpService::instance().snapshot();
            wifi_ap_record_t ap{};
            const bool associated = view.status.connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
            portENTER_CRITICAL(&lock);
            state.connected = view.status.connected;
            state.configured = state.configured || view.status.connected;
            state.connecting = view.status.trial || view.status.state == "reconnecting" || view.status.state == "restoring";
            state.ap_active = view.status.ap_active;
            state.intentional_reconnect = view.status.intentional_reconnect;
            state.clock_synced = clock.timestamp_ms.has_value();
            state.rssi = associated ? ap.rssi : 0;
            state.power_save_known = view.power_save_known;
            state.power_save_error = view.power_save_error;
            state.power_save = view.power_save == device_network::WifiPowerSave::None ? METER_WIFI_PS_NONE :
                view.power_save == device_network::WifiPowerSave::MinModem ? METER_WIFI_PS_MIN_MODEM : METER_WIFI_PS_MAX_MODEM;
            const auto& d = view.diagnostics;
            state.raw_events=d.raw_events; state.queued_events=d.queued_events; state.queue_overflows=d.queue_overflows;
            state.discarded_events=d.discarded_events; state.processed_events=d.processed_events;
            state.raw_disconnects=d.raw_disconnects; state.processed_disconnects=d.processed_disconnects;
            state.link_losses=d.link_losses; state.other_disconnects=d.other_disconnects;
            state.disconnect_boundaries=d.disconnect_boundaries;state.ignored_disconnects=d.ignored_disconnects;
            state.connect_calls=d.connect_calls; state.connect_failures=d.connect_failures; state.configuration_failures=d.configuration_failures;
            state.initial_connections=d.initial_connections; state.ip_reconnections=d.reconnections; state.ip_updates=d.ip_updates;
            state.reason_4=d.reason_4; state.reason_200=d.reason_200; state.reason_2=d.reason_2; state.reason_8=d.reason_8; state.reason_other=d.reason_other;
            state.last_connected_ms=d.last_connected_ms; state.last_disconnected_ms=d.last_disconnected_ms;
            state.last_connected_known=d.last_connected_known; state.last_disconnected_known=d.last_disconnect_known;
            state.lost_ip_events=d.lost_ip_events;state.lost_ip_query_errors=d.lost_ip_query_errors;
            state.lost_ip_reconciliations=d.lost_ip_reconciliations;state.lost_ip_reconcile_pending=d.lost_ip_reconcile_pending;
            state.retry_seconds = 5;
            strlcpy(state.ssid,view.status.ssid.c_str(),sizeof(state.ssid));
            strlcpy(state.ip,view.status.sta_ip.c_str(),sizeof(state.ip));
            strlcpy(state.hostname,view.hostname.c_str(),sizeof(state.hostname));
            portEXIT_CRITICAL(&lock);
            next_snapshot = now + kSnapshotUs;
        }
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
    }
}
}

extern "C" esp_err_t meter_network_start()
{
    if (launched) return ESP_ERR_INVALID_STATE;
    launched = true;
    if (meter_persistence_initialize() != ESP_OK) return ESP_ERR_NO_MEM;
    ready = xEventGroupCreateStatic(&ready_storage);
    if (!ready || xTaskCreate(network_task,"meter_network",kStackBytes,nullptr,kPriority,nullptr) != pdPASS)
        return ESP_ERR_NO_MEM;
    if (!(xEventGroupWaitBits(ready,kReady,pdFALSE,pdTRUE,pdMS_TO_TICKS(kStartupTimeoutMs)) & kReady)) return ESP_ERR_TIMEOUT;
    portENTER_CRITICAL(&lock);
    const auto result = startup_result;
    portEXIT_CRITICAL(&lock);
    return result;
}

extern "C" void meter_network_snapshot(meter_network_snapshot_t* out)
{
    portENTER_CRITICAL(&lock);
    *out = state;
    portEXIT_CRITICAL(&lock);
}

device_network::NetworkOwner& meter_network_owner() { return context().owner; }
device_storage::KeyValueStore& meter_config_store() { return context().store; }
extern "C" void meter_network_set_poll_observer(meter_network_poll_observer_t observer) { poll_observer.store(observer,std::memory_order_release); }
extern "C" uint32_t meter_network_hold() { return context().owner.begin_hold(); }
extern "C" void meter_network_release_hold(uint32_t token) { context().owner.end_hold(token); }
extern "C" bool meter_network_begin_background() { return context().owner.begin_background_work(); }
extern "C" void meter_network_end_background() { context().owner.end_background_work(); }

MeterTimeStatus meter_time_status()
{
    auto& ctx = context();
    MeterTimeStatus result;
    { std::lock_guard<std::mutex> guard(ctx.time_mutex); result.server = ctx.time_server; result.settings_error = ctx.time_settings_error; }
    auto& service = device_time::SntpService::instance();
    const auto snapshot = service.snapshot();
    result.available = service.available();
    result.synchronized = service.attempt_synchronized();
    result.attempt_age_ms = service.attempt_age_ms();
    result.utc_ms = snapshot.timestamp_ms;
    result.last_sync_age_ms = snapshot.last_sync_age_ms;
    return result;
}

MeterTimeResult meter_time_set_server(const std::string& server)
{
    if (!device_time::valid_server(server)) return MeterTimeResult::Invalid;
    auto& ctx = context();
    std::unique_lock<std::mutex> operation(ctx.time_operation, std::try_to_lock);
    if (!operation.owns_lock() || !meter_network_begin_background()) return MeterTimeResult::Busy;
    const std::vector<uint8_t> value(server.begin(), server.end());
    std::vector<uint8_t> verified;
    const bool saved = ctx.store.put(kTimeServerKey, value) == device_storage::Result::Ok &&
        ctx.store.get(kTimeServerKey, &verified) == device_storage::Result::Ok && verified == value;
    if (!saved) {
        { std::lock_guard<std::mutex> guard(ctx.time_mutex); ctx.time_settings_error = true; }
        meter_network_end_background();
        return MeterTimeResult::Failed;
    }
    { std::lock_guard<std::mutex> guard(ctx.time_mutex); ctx.time_server = server; ctx.time_settings_error = false; }
    const bool applied = device_time::SntpService::instance().reconfigure(server.c_str());
    meter_network_end_background();
    return applied ? MeterTimeResult::Ok : MeterTimeResult::Failed;
}
