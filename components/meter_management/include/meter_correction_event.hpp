#pragma once

#include "event_journal/store.hpp"
#include "meter_math.h"
#include <array>
#include <optional>

namespace meter {
inline constexpr uint16_t kReadingCorrectionEvent=0x1101,kFactorChangeEvent=0x1102,kCommissionEvent=0x1103,kUncertainCorrectionEvent=0x1104;
struct CorrectionEvent {
    uint64_t revision=0,previous_mwh=0,requested_mwh=0,cutoff_uptime_us=0;
    uint32_t previous_k=0,requested_k=0;
    std::array<char,METER_EPOCH_BYTES> operation_id{},previous_epoch{},counter_epoch{},origin_boot_id{};
    std::optional<int64_t> timestamp_ms;
    uint8_t kind=0;
    bool previous_valid=false,uncertain=false;
};
bool encode_correction_event(const meter_record_t& record,event_journal::Record* out);
bool decode_correction_event(const event_journal::Record& record,CorrectionEvent* out);
bool same_correction_operation(const event_journal::Record& left,const event_journal::Record& right);
bool equal_correction_event(const CorrectionEvent& left,const CorrectionEvent& right);
enum class CorrectionAuditResult { Ok,Conflict,Unavailable };
CorrectionAuditResult persist_correction_event(event_journal::Store& store,const meter_record_t& record);
}
