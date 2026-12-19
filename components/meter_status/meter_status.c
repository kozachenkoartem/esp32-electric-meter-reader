#include "meter_status.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include "cJSON.h"
#include "device_diagnostics.h"
#include "meter_state.h"
#include "pulse_counter.h"
#include "bench_generator.h"
#include "meter_network.h"
#include "esp_app_desc.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static char s_boot_id[33];
static _Atomic(meter_transport_reader_t) s_transport_reader;
static _Atomic(meter_web_reader_t) s_web_reader;

void meter_status_init(void)
{
    unsigned char random[16];
    esp_fill_random(random, sizeof(random));
    for (unsigned i = 0; i < 16; ++i) snprintf(s_boot_id + i * 2, 3, "%02x", random[i]);
}
const char *meter_boot_id(void) { return s_boot_id; }
const char *meter_mode(void) {
#if CONFIG_METER_TEST_MODE
    return "test";
#else
    return "production";
#endif
}
const char *meter_topic_prefix(void) {
#if CONFIG_METER_TEST_MODE
    return "atlas/test/meter";
#else
    return "atlas/meter";
#endif
}
void meter_status_transport(meter_transport_reader_t reader) { atomic_store_explicit(&s_transport_reader,reader,memory_order_release); }
void meter_status_web(meter_web_reader_t reader) { atomic_store_explicit(&s_web_reader,reader,memory_order_release); }

static bool u64(cJSON *object, const char *key, uint64_t value)
{
    char text[21];
    snprintf(text, sizeof(text), "%" PRIu64, value);
    return cJSON_AddStringToObject(object, key, text) != NULL;
}

static bool correction_json(cJSON *root, const meter_correction_receipt_t *receipt, bool uncertain)
{
    const char *kind = receipt->kind == METER_CORRECTION_READING ? "reading" :
        receipt->kind == METER_CORRECTION_FACTOR ? "factor" :
        receipt->kind == METER_CORRECTION_COMMISSION ? "commission" : NULL;
    if (!kind) return false;
    cJSON *item = cJSON_AddObjectToObject(root, "correction");
    if (!item) return false;
    return u64(item,"revision",receipt->revision) &&
        cJSON_AddStringToObject(item,"operation_id",receipt->operation_id) &&
        cJSON_AddStringToObject(item,"kind",kind) &&
        cJSON_AddStringToObject(item,"outcome",uncertain ? "uncertain" : "completed") &&
        cJSON_AddStringToObject(item,"previous_epoch",receipt->previous_epoch) &&
        cJSON_AddBoolToObject(item,"previous_valid",receipt->previous_valid) &&
        u64(item,"previous_mwh",receipt->previous_mwh) && u64(item,"requested_mwh",receipt->requested_mwh) &&
        cJSON_AddNumberToObject(item,"previous_k",receipt->previous_k) &&
        cJSON_AddNumberToObject(item,"requested_k",receipt->requested_k) &&
        cJSON_AddStringToObject(item,"origin_boot_id",receipt->origin_boot_id) &&
        u64(item,"cutoff_uptime_us",receipt->cutoff_uptime_us) &&
        (receipt->timestamp_valid ? u64(item,"timestamp_ms",receipt->timestamp_ms) : cJSON_AddNullToObject(item,"timestamp_ms") != NULL);
}

static void optional_uptime(cJSON *object, const char *key, int64_t value_us)
{
    if (value_us > 0) u64(object, key, value_us / 1000);
    else cJSON_AddNullToObject(object, key);
}

static const char *reset_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external_reset";
    case ESP_RST_SW: return "software_reset";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_USB: return "usb_reset";
    default: return "other";
    }
}

static const char *power_save_name(const meter_network_snapshot_t *network)
{
    if (!network->power_save_known) return NULL;
    switch (network->power_save) {
    case METER_WIFI_PS_NONE: return "none";
    case METER_WIFI_PS_MIN_MODEM: return "min_modem";
    case METER_WIFI_PS_MAX_MODEM: return "max_modem";
    default: return NULL;
    }
}

static const char *disconnect_reason_name(unsigned reason)
{
    enum { auth_expired=2, association_expired=4, association_leave=8, beacon_timeout=200 };
    switch (reason) {
    case auth_expired: return "authentication_expired";
    case association_expired: return "association_expired_or_inactive";
    case association_leave: return "association_leave";
    case beacon_timeout: return "beacon_timeout";
    default: return "other_or_unknown";
    }
}

static const char *mqtt_error_name(int type)
{
    enum { transport_error=1, broker_refused=2, subscription_error=3 };
    switch (type) {
    case transport_error: return "transport";
    case broker_refused: return "connection_refused";
    case subscription_error: return "subscription";
    default: return "other_or_unknown";
    }
}

typedef struct {
    meter_snapshot_t meter;
    pulse_counter_snapshot_t pulses;
    int64_t now;
} diagnostic_sensor_t;

static bool diagnostic_sensor(char *buffer, size_t size, void *context)
{
    const diagnostic_sensor_t *s = context;
    const meter_snapshot_t *meter = &s->meter;
    const pulse_counter_snapshot_t *pulses = &s->pulses;
    bool valid = meter->absolute_valid && !pulses->integrity_fault && !meter->record.integrity_flags;
    double watts, hz;
    bool power_valid = valid && meter->last_pulse_us && s->now >= meter->last_pulse_us &&
        meter_power(meter->record.impulses_per_kwh,meter->last_interval_us,s->now-meter->last_pulse_us,&watts,&hz);
    cJSON *sensor=cJSON_CreateObject();
    if (!sensor) return false;
    bool ok = cJSON_AddStringToObject(sensor,"status",valid ? "valid" : "invalid") &&
        u64(sensor,"pulse_total",meter->record.pulse_total) &&
        (valid ? u64(sensor,"energy_mwh",meter->record.current_mwh) : cJSON_AddNullToObject(sensor,"energy_mwh") != NULL) &&
        (power_valid ? cJSON_AddNumberToObject(sensor,"power_w",watts) : cJSON_AddNullToObject(sensor,"power_w")) &&
        cJSON_AddStringToObject(sensor,"power_status",power_valid ? "valid" : meter->last_interval_us ? "stale" : "insufficient_pulses") &&
        (meter->last_pulse_us && s->now >= meter->last_pulse_us ? u64(sensor,"last_pulse_age_ms",(s->now-meter->last_pulse_us)/1000) :
            cJSON_AddNullToObject(sensor,"last_pulse_age_ms") != NULL) &&
        cJSON_AddStringToObject(sensor,"storage_state",meter->storage_state) && u64(sensor,"storage_errors",meter->storage_errors) &&
        u64(sensor,"queue_overflows",pulses->queue_overflows) && u64(sensor,"processing_errors",pulses->timestamp_errors) &&
        cJSON_AddBoolToObject(sensor,"integrity_fault",pulses->integrity_fault || meter->record.integrity_flags);
    if (ok) ok=cJSON_PrintPreallocated(sensor,buffer,(int)size,false);
    cJSON_Delete(sensor);
    return ok;
}

bool meter_diagnostics_json(uint64_t connection, uint64_t sequence, char *buffer, size_t size)
{
    diagnostic_sensor_t sensor = {0};
    meter_network_snapshot_t network;
    meter_transport_snapshot_t transport = {0};
    pulse_counter_snapshot(&sensor.pulses);
    meter_state_snapshot(&sensor.meter);
    meter_network_snapshot(&network);
    meter_transport_reader_t reader = atomic_load_explicit(&s_transport_reader,memory_order_acquire);
    if (reader) reader(&transport);
    sensor.now = esp_timer_get_time();
    if (sensor.now < 0) return false;
    char timestamp[24];
    const char *observed_at = NULL;
    if (network.clock_synced) {
        time_t wall = time(NULL);
        struct tm utc;
        if (gmtime_r(&wall,&utc) && strftime(timestamp,sizeof(timestamp),"%Y-%m-%dT%H:%M:%SZ",&utc)) observed_at=timestamp;
    }
    const device_diagnostics_snapshot_t snapshot = {
        .device_id=CONFIG_METER_DEVICE_ID, .device_type="electricity_meter", .mode=meter_mode(),
        .firmware_version=esp_app_get_description()->version, .boot_id=meter_boot_id(), .reset_reason=reset_name(esp_reset_reason()),
        .observed_at=observed_at, .connection_seq=connection, .sequence=sequence, .uptime_ms=sensor.now/1000,
        .wifi_connected=network.connected, .wifi_rssi_known=network.connected && network.rssi<0, .wifi_rssi=network.rssi,
        .wifi_reconnects=network.reconnects, .wifi_disconnect_events=network.raw_disconnects,
        .wifi_successful_reconnections=network.ip_reconnections,
        .wifi_connect_calls=network.connect_calls, .wifi_queue_overflows=network.queue_overflows,
        .wifi_last_disconnect_reason=network.last_disconnect_reason,
        .wifi_power_save=power_save_name(&network), .wifi_power_save_error=network.power_save_error,
        .mqtt_connected=transport.connected, .mqtt_errors=transport.errors,
        .mqtt_acks=transport.acknowledgements, .mqtt_dropped=transport.dropped, .mqtt_reconnects=transport.reconnects,
        .mqtt_enqueued=transport.enqueued, .mqtt_serialization_errors=transport.serialization_errors,
        .mqtt_ack_timeouts=transport.ack_timeouts, .mqtt_notice_overflows=transport.notice_overflows,
        .mqtt_connect_events=transport.connect_events, .mqtt_disconnect_events=transport.disconnect_events,
        .mqtt_error_events=transport.mqtt_error_events, .mqtt_start_errors=transport.start_errors,
        .mqtt_enqueue_errors=transport.enqueue_errors, .mqtt_outbox_full=transport.outbox_full,
        .mqtt_connection_timeouts=transport.connection_timeouts, .mqtt_enqueue_stalls=transport.enqueue_stalls,
        .mqtt_teardown_errors=transport.teardown_errors, .mqtt_last_error_known=transport.last_error_known,
        .mqtt_last_error_type=transport.last_error_type, .mqtt_last_error_code=transport.last_error_code,
        .mqtt_outbox_known=transport.outbox_known, .mqtt_outbox_bytes=transport.outbox_bytes,
        .mqtt_pending=transport.pending, .last_mqtt_enqueue_known=transport.last_publish_us>0,
        .last_mqtt_enqueue_ms=transport.last_publish_us>0 ? transport.last_publish_us/1000 : 0,
        .last_mqtt_ack_known=transport.last_ack_us>0, .last_mqtt_ack_ms=transport.last_ack_us>0 ? transport.last_ack_us/1000 : 0,
        .free_heap=esp_get_free_heap_size(), .minimum_free_heap=esp_get_minimum_free_heap_size(),
        .largest_free_block=heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
        .sensor=diagnostic_sensor, .sensor_context=&sensor,
    };
    return device_diagnostics_encode(&snapshot,buffer,size);
}

bool meter_status_json(const char *kind, uint64_t connection, uint64_t sequence, char *buffer, size_t size)
{
    meter_snapshot_t meter;
    pulse_counter_snapshot_t pulses;
    meter_network_snapshot_t network;
    bench_snapshot_t bench;
    meter_transport_snapshot_t transport = {0};
    meter_web_snapshot_t web = {0};
    pulse_counter_snapshot(&pulses);
    if (pulses.integrity_fault) meter_state_integrity_fault();
    meter_state_snapshot(&meter);
    meter_network_snapshot(&network);
    bench_generator_snapshot(&bench);
    meter_transport_reader_t transport_reader = atomic_load_explicit(&s_transport_reader,memory_order_acquire);
    if (transport_reader) transport_reader(&transport);
    meter_web_reader_t web_reader = atomic_load_explicit(&s_web_reader,memory_order_acquire);
    if (web_reader) web_reader(&web);
    int64_t now = esp_timer_get_time();
    double watts, hz;
    bool fresh = !pulses.integrity_fault && !meter.record.integrity_flags && meter.last_pulse_us && meter_power(meter.record.impulses_per_kwh, meter.last_interval_us,
                                                    now - meter.last_pulse_us, &watts, &hz);
    cJSON *root = cJSON_CreateObject();
    if (!root) return false;
    cJSON_AddNumberToObject(root, "schema_version", 1);
    cJSON_AddStringToObject(root, "device_id", CONFIG_METER_DEVICE_ID);
    cJSON_AddStringToObject(root, "meter_id", CONFIG_METER_ID);
    cJSON_AddStringToObject(root, "mode", meter_mode());
    cJSON_AddStringToObject(root, "boot_id", s_boot_id);
    cJSON_AddStringToObject(root, "kind", kind);
    u64(root, "connection_seq", connection);
    u64(root, "sequence", sequence);
    u64(root, "uptime_ms", now / 1000);
    time_t wall = time(NULL);
    bool synced = network.clock_synced;
    cJSON_AddBoolToObject(root, "clock_synced", synced);
    if (synced) {
        struct tm utc;
        char text[24];
        gmtime_r(&wall, &utc);
        strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
        cJSON_AddStringToObject(root, "observed_at", text);
    } else cJSON_AddNullToObject(root, "observed_at");
    cJSON_AddStringToObject(root, "counter_epoch", meter.record.counter_epoch);
    if (meter.record.record_version == METER_RECORD_VERSION_CORRECTION) {
        u64(root, "correction_revision", meter.record.correction.revision);
        u64(root, "correction_boot_sequence", meter.record.correction.boot_sequence);
        if (strcmp(kind,"power") && !meter.record.correction.pending &&
            !correction_json(root,&meter.record.correction,(meter.record.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN)!=0)) {
            cJSON_Delete(root);
            return false;
        }
    }
    cJSON_AddBoolToObject(root, "absolute_valid", meter.absolute_valid);
    u64(root, "pulse_total", meter.record.pulse_total);
    u64(root, "initial_mwh", meter.record.initial_mwh);
    cJSON_AddNumberToObject(root, "impulses_per_kwh", meter.record.impulses_per_kwh);
    if (meter.absolute_valid) {
        u64(root, "energy_mwh", meter.record.current_mwh);
        char reading[40];
        snprintf(reading, sizeof(reading), "%" PRIu64 ".%06" PRIu64, meter.record.current_mwh / 1000000, meter.record.current_mwh % 1000000);
        cJSON_AddStringToObject(root, "energy_kwh", reading);
    } else {
        cJSON_AddNullToObject(root, "energy_mwh");
        cJSON_AddNullToObject(root, "energy_kwh");
    }
    cJSON_AddNumberToObject(root, "energy_remainder", meter.record.remainder);
    if (fresh) {
        cJSON_AddNumberToObject(root, "power_w", watts);
        cJSON_AddNumberToObject(root, "frequency_hz", hz);
    } else {
        cJSON_AddNullToObject(root, "power_w");
        cJSON_AddNullToObject(root, "frequency_hz");
    }
    cJSON_AddStringToObject(root, "power_status", fresh ? "valid" : meter.last_interval_us ? "stale" : "insufficient_pulses");
    if (meter.last_pulse_us) u64(root, "last_pulse_age_ms", (now - meter.last_pulse_us) / 1000);
    else cJSON_AddNullToObject(root, "last_pulse_age_ms");
    if (strcmp(kind, "power")) {
        cJSON *web_info = cJSON_AddObjectToObject(root,"web");
        cJSON_AddBoolToObject(web_info,"available",web.available);
        cJSON_AddStringToObject(web_info,"scheme","https");
        cJSON_AddNumberToObject(web_info,"port",443);
        cJSON_AddStringToObject(web_info,"path","/meter");
        if (web.available) cJSON_AddStringToObject(web_info,"certificate_sha256",web.certificate_sha256);
        cJSON *storage = cJSON_AddObjectToObject(root, "storage");
        cJSON_AddStringToObject(storage, "state", meter.storage_state);
        cJSON_AddStringToObject(storage, "error", esp_err_to_name(meter.storage_error));
        u64(storage, "saved_pulses", meter.saved_pulses);
        u64(storage, "unsaved_pulses", meter.record.pulse_total >= meter.saved_pulses ? meter.record.pulse_total - meter.saved_pulses : 0);
        u64(storage, "generation", meter.saved_generation);
        u64(storage, "successful_writes", meter.save_count);
        u64(storage, "errors", meter.storage_errors);
        optional_uptime(storage, "last_save_uptime_ms", meter.last_save_us);
        unsigned save_seconds = 600;
#if CONFIG_METER_TEST_MODE
        if (!CONFIG_METER_TEST_STRESS_SECONDS || now < (int64_t)CONFIG_METER_TEST_STRESS_SECONDS * 1000000) save_seconds = CONFIG_METER_TEST_SAVE_SECONDS;
#endif
        cJSON_AddNumberToObject(storage, "save_interval_seconds", save_seconds);
        u64(storage, "last_flash_duration_us", meter.last_flash_duration_us);
        u64(storage, "nvs_erases", meter.nvs_erases);
        u64(storage, "max_erase_duration_us", meter.max_erase_duration_us);
        u64(storage, "overlapped_erases", meter.overlapped_erases);
        u64(storage, "generated_during_erases", meter.generated_during_erases);
        u64(storage, "captured_during_erases", meter.captured_during_erases);
        cJSON *diag = cJSON_AddObjectToObject(root, "diagnostics");
        u64(diag, "received", pulses.accepted);
        u64(diag, "falling", pulses.falling);
        u64(diag, "rising", pulses.rising);
        u64(diag, "rejected", pulses.rejected);
        u64(diag, "repeats", pulses.repeats);
        u64(diag, "queue_overflows", pulses.queue_overflows);
        u64(diag, "processing_errors", pulses.timestamp_errors);
        u64(diag, "level_mismatches", pulses.level_mismatches);
        u64(diag, "captured_edges", pulses.captured_edges);
        cJSON_AddNumberToObject(diag, "queue_high_water", pulses.queue_high_water);
        cJSON_AddBoolToObject(diag, "integrity_fault", pulses.integrity_fault || meter.record.integrity_flags);
        cJSON_AddBoolToObject(diag,"processing_paused",pulses.processing_paused);
        optional_uptime(diag,"restart_cutoff_uptime_ms",pulses.restart_cutoff_us);
        cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
        cJSON_AddBoolToObject(wifi, "configured", network.configured);
        cJSON_AddBoolToObject(wifi, "connected", network.connected);
        cJSON_AddBoolToObject(wifi,"ap_active",network.ap_active);
        cJSON_AddStringToObject(wifi,"hostname",network.hostname);
        cJSON_AddStringToObject(wifi, "ssid", network.ssid);
        cJSON_AddStringToObject(wifi, "ip", network.ip);
        if (network.connected && network.rssi < 0) cJSON_AddNumberToObject(wifi, "rssi", network.rssi);
        else cJSON_AddNullToObject(wifi, "rssi");
        cJSON_AddStringToObject(wifi, "state", !network.configured ? (network.ap_active ? "setup_ap" : "disabled") : network.paused ? "paused" : network.connected ? "connected" : network.connecting ? "connecting" : "retry_wait");
        cJSON_AddNumberToObject(wifi, "last_disconnect_reason", network.last_disconnect_reason);
        if (!strcmp(kind,"status")) {
        cJSON_AddStringToObject(wifi,"last_disconnect_reason_name",disconnect_reason_name(network.last_disconnect_reason));
        u64(wifi,"raw_disconnect_events",network.raw_disconnects);
        u64(wifi,"processed_disconnect_events",network.processed_disconnects);
        u64(wifi,"link_loss_or_failed_attempt",network.link_losses);
        u64(wifi,"other_or_unclassified_disconnects",network.other_disconnects);
        u64(wifi,"disconnect_boundaries",network.disconnect_boundaries);u64(wifi,"ignored_disconnects",network.ignored_disconnects);
        u64(wifi,"connect_calls",network.connect_calls);u64(wifi,"connect_failures",network.connect_failures);
        u64(wifi,"configuration_failures",network.configuration_failures);
        u64(wifi,"initial_connections",network.initial_connections);u64(wifi,"successful_reconnections",network.ip_reconnections);
        u64(wifi,"ip_updates",network.ip_updates);
        u64(wifi,"events_raw",network.raw_events);u64(wifi,"events_queued",network.queued_events);
        u64(wifi,"events_dropped",network.queue_overflows);u64(wifi,"events_discarded",network.discarded_events);
        u64(wifi,"events_processed",network.processed_events);
        u64(wifi,"lost_ip_events",network.lost_ip_events);u64(wifi,"lost_ip_query_errors",network.lost_ip_query_errors);
        u64(wifi,"lost_ip_reconciliations",network.lost_ip_reconciliations);
        cJSON_AddBoolToObject(wifi,"lost_ip_reconcile_pending",network.lost_ip_reconcile_pending);
        cJSON *reasons=cJSON_AddObjectToObject(wifi,"disconnect_reasons");
        if (reasons) { u64(reasons,"4",network.reason_4);u64(reasons,"200",network.reason_200);u64(reasons,"2",network.reason_2);
            u64(reasons,"8",network.reason_8);u64(reasons,"other",network.reason_other); }
        if (network.last_connected_known) u64(wifi,"last_connected_uptime_ms",network.last_connected_ms);
        else cJSON_AddNullToObject(wifi,"last_connected_uptime_ms");
        if (network.last_disconnected_known) u64(wifi,"last_disconnected_uptime_ms",network.last_disconnected_ms);
        else cJSON_AddNullToObject(wifi,"last_disconnected_uptime_ms");
        if (network.connected && network.last_connected_known && now>=0 && (uint64_t)(now/1000) >= network.last_connected_ms)
            u64(wifi,"connection_duration_ms",(uint64_t)(now/1000)-network.last_connected_ms);
        else cJSON_AddNullToObject(wifi,"connection_duration_ms");
        const char *power_save=power_save_name(&network);
        if (power_save) cJSON_AddStringToObject(wifi,"power_save",power_save);
        else cJSON_AddNullToObject(wifi,"power_save");
        cJSON_AddBoolToObject(wifi,"power_save_error",network.power_save_error);
        }
        u64(wifi, "reconnects", network.reconnects);
        u64(wifi, "errors", network.errors);
        cJSON *mqtt = cJSON_AddObjectToObject(root, "mqtt");
        cJSON_AddBoolToObject(mqtt, "configured", transport.configured);
        cJSON_AddBoolToObject(mqtt, "connected", transport.connected);
        u64(mqtt, "publish_errors", transport.errors);
        u64(mqtt, "acknowledgements", transport.acknowledgements);
        u64(mqtt, "dropped", transport.dropped);
        if (!strcmp(kind,"status")) {
        u64(mqtt,"connect_events",transport.connect_events);u64(mqtt,"disconnect_events",transport.disconnect_events);
        u64(mqtt,"reconnects",transport.reconnects);u64(mqtt,"mqtt_error_events",transport.mqtt_error_events);
        u64(mqtt,"start_errors",transport.start_errors);u64(mqtt,"enqueue_errors",transport.enqueue_errors);
        u64(mqtt,"outbox_full",transport.outbox_full);u64(mqtt,"notice_overflows",transport.notice_overflows);
        u64(mqtt,"ack_timeouts",transport.ack_timeouts);u64(mqtt,"connection_timeouts",transport.connection_timeouts);
        u64(mqtt,"enqueue_stalls",transport.enqueue_stalls);u64(mqtt,"teardown_errors",transport.teardown_errors);
        if (transport.last_error_known) {
            cJSON_AddNumberToObject(mqtt,"last_error_type",transport.last_error_type);
            cJSON_AddStringToObject(mqtt,"last_error_category",mqtt_error_name(transport.last_error_type));
            cJSON_AddNumberToObject(mqtt,"last_error_code",transport.last_error_code);
        } else { cJSON_AddNullToObject(mqtt,"last_error_type");cJSON_AddNullToObject(mqtt,"last_error_category");cJSON_AddNullToObject(mqtt,"last_error_code"); }
        if (transport.outbox_known) cJSON_AddNumberToObject(mqtt,"outbox_bytes",transport.outbox_bytes);
        else cJSON_AddNullToObject(mqtt,"outbox_bytes");
        optional_uptime(mqtt,"last_connected_uptime_ms",transport.last_connected_us);
        optional_uptime(mqtt,"last_disconnected_uptime_ms",transport.last_disconnected_us);
        if (transport.connected && transport.last_connected_us>0 && now>=transport.last_connected_us)
            u64(mqtt,"connection_duration_ms",(now-transport.last_connected_us)/1000);
        else cJSON_AddNullToObject(mqtt,"connection_duration_ms");
        if (transport.last_ack_us>0 && now>=transport.last_ack_us) u64(mqtt,"last_ack_age_ms",(now-transport.last_ack_us)/1000);
        else cJSON_AddNullToObject(mqtt,"last_ack_age_ms");
        }
        optional_uptime(mqtt, "last_publish_uptime_ms", transport.last_publish_us);
        optional_uptime(mqtt, "last_ack_uptime_ms", transport.last_ack_us);
        cJSON_AddNumberToObject(mqtt, "pending", transport.pending);
        cJSON_AddStringToObject(mqtt, "atlas_persistence", "unknown");
        cJSON *test = cJSON_AddObjectToObject(root, "bench");
        cJSON_AddBoolToObject(test, "active", bench.active);
        cJSON_AddBoolToObject(test, "finished", bench.finished);
        cJSON_AddBoolToObject(test, "timing_error", bench.timing_error);
        u64(test, "generated", bench.generated);
        u64(test, "matched", bench.matched);
        u64(test, "missing", bench.missing);
        u64(test, "extra", bench.extra);
        u64(test, "dark_pulses", bench.dark_pulses);
        u64(test, "completed_series", bench.completed_series);
        cJSON_AddNumberToObject(test, "rate_millihz", bench.rate_millihz);
        cJSON_AddNumberToObject(test, "width_us", bench.width_us);
        cJSON *system = cJSON_AddObjectToObject(root, "system");
        cJSON_AddStringToObject(system, "firmware", esp_app_get_description()->version);
        cJSON_AddNumberToObject(system, "reset_reason", esp_reset_reason());
        cJSON_AddStringToObject(system, "reset_reason_name", reset_name(esp_reset_reason()));
        cJSON_AddNumberToObject(system, "free_heap", esp_get_free_heap_size());
        cJSON_AddNumberToObject(system, "minimum_free_heap", esp_get_minimum_free_heap_size());
        if (!strcmp(kind,"status")) {
            cJSON_AddNumberToObject(system,"largest_free_block",heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            cJSON_AddNullToObject(system,"allocation_failures");
        }
    }
    bool ok = cJSON_PrintPreallocated(root, buffer, size, false);
    cJSON_Delete(root);
    return ok;
}
