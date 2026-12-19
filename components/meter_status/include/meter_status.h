#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { METER_STATUS_RESPONSE_BYTES = 6144 };
typedef struct {
    bool configured, connected;
    uint64_t errors, acknowledgements, dropped, connection_seq;
    int64_t last_publish_us, last_ack_us;
    unsigned pending;
    uint64_t reconnects;
    uint64_t enqueued, serialization_errors, ack_timeouts, notice_overflows;
    uint64_t connection_timeouts, teardown_errors, enqueue_stalls;
    uint64_t connect_events, disconnect_events, mqtt_error_events, start_errors, enqueue_errors, outbox_full;
    int64_t last_connected_us, last_disconnected_us;
    bool last_error_known, outbox_known;
    int last_error_type, last_error_code, outbox_bytes;
} meter_transport_snapshot_t;
typedef void (*meter_transport_reader_t)(meter_transport_snapshot_t *snapshot);
typedef struct {
    bool available;
    char certificate_sha256[65];
} meter_web_snapshot_t;
typedef void (*meter_web_reader_t)(meter_web_snapshot_t *snapshot);
void meter_status_init(void);
const char *meter_boot_id(void);
const char *meter_mode(void);
const char *meter_topic_prefix(void);
void meter_status_transport(meter_transport_reader_t reader);
void meter_status_web(meter_web_reader_t reader);
bool meter_status_json(const char *kind, uint64_t connection, uint64_t sequence, char *buffer, size_t size);
bool meter_diagnostics_json(uint64_t connection, uint64_t sequence, char *buffer, size_t size);
#ifdef __cplusplus
}
#endif
