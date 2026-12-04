#include "meter_correction_event.hpp"
#include "event_journal/codec.hpp"
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace meter {
namespace {
constexpr size_t kOffset=240;
constexpr char kMagic[]="MCR1";
constexpr size_t kIdLength=METER_EPOCH_BYTES-1;
constexpr uint8_t kSystem=6,kAccepted=2,kDevice=3;
constexpr uint64_t kMwhPerKwh=1000000;
template<class T> void put(uint8_t* bytes,size_t offset,T value) {
    for(size_t i=0;i<sizeof(T);++i)bytes[offset+i]=static_cast<uint8_t>(value>>(i*8));
}
template<class T> T get(const uint8_t* bytes,size_t offset) {
    T value=0;for(size_t i=0;i<sizeof(T);++i)value|=static_cast<T>(bytes[offset+i])<<(i*8);return value;
}
bool identifier(const std::array<char,METER_EPOCH_BYTES>& value) {
    if(value[kIdLength]!=0)return false;
    for(size_t i=0;i<kIdLength;++i){const char c=value[i];if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;}
    return true;
}
uint16_t code(uint8_t kind) {
    switch(kind){case METER_CORRECTION_READING:return kReadingCorrectionEvent;
    case METER_CORRECTION_FACTOR:return kFactorChangeEvent;
    case METER_CORRECTION_COMMISSION:return kCommissionEvent;default:return 0;}
}
bool subject(uint8_t kind,bool previous_valid,uint64_t previous_mwh,uint64_t requested_mwh,
             uint32_t previous_k,uint32_t requested_k,std::array<char,64>* out)
{
    out->fill(0);
    int count;
    if(kind==METER_CORRECTION_FACTOR)
        count=std::snprintf(out->data(),out->size(),"%" PRIu32 " -> %" PRIu32 " pulses/kWh",previous_k,requested_k);
    else if(previous_valid)
        count=std::snprintf(out->data(),out->size(),"%" PRIu64 ".%06" PRIu64 " -> %" PRIu64 ".%06" PRIu64 " kWh",
            previous_mwh/kMwhPerKwh,previous_mwh%kMwhPerKwh,requested_mwh/kMwhPerKwh,requested_mwh%kMwhPerKwh);
    else count=std::snprintf(out->data(),out->size(),"Unknown -> %" PRIu64 ".%06" PRIu64 " kWh",
            requested_mwh/kMwhPerKwh,requested_mwh%kMwhPerKwh);
    return count>=0&&static_cast<size_t>(count)<out->size();
}
}

bool encode_correction_event(const meter_record_t& record,event_journal::Record* out)
{
    if(!out||record.record_version!=METER_RECORD_VERSION_CORRECTION||!meter_record_valid(&record))return false;
    const auto& receipt=record.correction;
    event_journal::Event event;
    event.type=kSystem;event.result=kAccepted;event.source=kDevice;
    event.event_code=receipt.install_unconfirmed ? kUncertainCorrectionEvent : code(receipt.kind);
    event.elapsed_ms=receipt.cutoff_uptime_us/1000;
    if(receipt.timestamp_valid)event.timestamp_ms=static_cast<int64_t>(receipt.timestamp_ms);
    std::memcpy(event.request_id.data(),receipt.operation_id,METER_EPOCH_BYTES);
    if(!subject(receipt.kind,receipt.previous_valid,receipt.previous_mwh,receipt.requested_mwh,
                receipt.previous_k,receipt.requested_k,&event.name))return false;
    *out=event_journal::encode_event(event);
    auto* bytes=out->bytes.data();
    std::memcpy(bytes+kOffset,kMagic,sizeof(kMagic)-1);
    put<uint64_t>(bytes,244,receipt.revision);
    put<uint64_t>(bytes,252,receipt.previous_mwh);
    put<uint64_t>(bytes,260,receipt.requested_mwh);
    put<uint32_t>(bytes,268,receipt.previous_k);
    put<uint32_t>(bytes,272,receipt.requested_k);
    put<uint64_t>(bytes,276,receipt.cutoff_uptime_us);
    bytes[284]=receipt.previous_valid ? 1 : 0;bytes[285]=receipt.kind;
    std::memcpy(bytes+286,receipt.operation_id,kIdLength);
    std::memcpy(bytes+318,receipt.previous_epoch,kIdLength);
    std::memcpy(bytes+350,record.counter_epoch,kIdLength);
    std::memcpy(bytes+382,receipt.origin_boot_id,kIdLength);
    bytes[414]=receipt.install_unconfirmed ? 1 : 0;
    return true;
}

bool decode_correction_event(const event_journal::Record& record,CorrectionEvent* out)
{
    if(!out)return false;
    const auto* bytes=record.bytes.data();
    if(std::memcmp(bytes+kOffset,kMagic,sizeof(kMagic)-1)||bytes[284]>1||bytes[414]>1)return false;
    const auto event=event_journal::decode_event(record);
    CorrectionEvent result;
    result.revision=get<uint64_t>(bytes,244);result.previous_mwh=get<uint64_t>(bytes,252);
    result.requested_mwh=get<uint64_t>(bytes,260);result.previous_k=get<uint32_t>(bytes,268);
    result.requested_k=get<uint32_t>(bytes,272);result.cutoff_uptime_us=get<uint64_t>(bytes,276);
    result.previous_valid=bytes[284]!=0;result.kind=bytes[285];result.uncertain=bytes[414]!=0;
    std::memcpy(result.operation_id.data(),bytes+286,kIdLength);
    std::memcpy(result.previous_epoch.data(),bytes+318,kIdLength);
    std::memcpy(result.counter_epoch.data(),bytes+350,kIdLength);
    std::memcpy(result.origin_boot_id.data(),bytes+382,kIdLength);
    result.timestamp_ms=event.timestamp_ms;
    if(!result.revision||!code(result.kind)||event.event_code!=(result.uncertain ? kUncertainCorrectionEvent : code(result.kind))||event.type!=kSystem||
        event.result!=kAccepted||event.source!=kDevice||!result.previous_k||result.previous_k>METER_MAX_IMPULSES_PER_KWH||
        !result.requested_k||result.requested_k>METER_MAX_IMPULSES_PER_KWH||
        !identifier(result.operation_id)||!identifier(result.previous_epoch)||!identifier(result.counter_epoch)||
        !identifier(result.origin_boot_id)||result.previous_epoch==result.counter_epoch||event.reason_code||event.ota||
        event.elapsed_ms!=result.cutoff_uptime_us/1000||(result.timestamp_ms&&*result.timestamp_ms<=0))return false;
    std::array<char,64> expected_subject{},expected_id{};
    std::memcpy(expected_id.data(),result.operation_id.data(),METER_EPOCH_BYTES);
    if(!subject(result.kind,result.previous_valid,result.previous_mwh,result.requested_mwh,
                result.previous_k,result.requested_k,&expected_subject)||event.name!=expected_subject||event.request_id!=expected_id)return false;
    *out=result;return true;
}

bool same_correction_operation(const event_journal::Record& left,const event_journal::Record& right)
{
    const auto* a=left.bytes.data();const auto* b=right.bytes.data();
    return !std::memcmp(a+kOffset,kMagic,sizeof(kMagic)-1)&&!std::memcmp(b+kOffset,kMagic,sizeof(kMagic)-1)&&
        !std::memcmp(a+286,b+286,kIdLength);
}

bool equal_correction_event(const CorrectionEvent& a,const CorrectionEvent& b)
{
    return a.revision==b.revision&&a.previous_mwh==b.previous_mwh&&a.requested_mwh==b.requested_mwh&&
        a.cutoff_uptime_us==b.cutoff_uptime_us&&a.previous_k==b.previous_k&&a.requested_k==b.requested_k&&
        a.operation_id==b.operation_id&&a.previous_epoch==b.previous_epoch&&a.counter_epoch==b.counter_epoch&&
        a.origin_boot_id==b.origin_boot_id&&a.timestamp_ms==b.timestamp_ms&&a.kind==b.kind&&a.previous_valid==b.previous_valid&&a.uncertain==b.uncertain;
}

CorrectionAuditResult persist_correction_event(event_journal::Store& store,const meter_record_t& record)
{
    event_journal::Record encoded;
    CorrectionEvent expected;
    if(!encode_correction_event(record,&encoded)||!decode_correction_event(encoded,&expected))return CorrectionAuditResult::Unavailable;
    bool inserted=false;
    if(store.append_once(&encoded,same_correction_operation,&inserted)!=event_journal::Result::Ok)return CorrectionAuditResult::Unavailable;
    struct Verification { const event_journal::Record* encoded;const CorrectionEvent* expected;unsigned matches;bool conflict; };
    Verification verification{&encoded,&expected,0,false};
    const auto visit=[](const event_journal::Record& entry,void* context){
        auto& v=*static_cast<Verification*>(context);
        if(!same_correction_operation(entry,*v.encoded))return;
        ++v.matches;CorrectionEvent actual;
        if(!decode_correction_event(entry,&actual)||!equal_correction_event(actual,*v.expected))v.conflict=true;
    };
    event_journal::Cursor next;bool more=false;
    if(store.visit_after({},event_journal::Store::kRecordCapacity,visit,nullptr,&verification,&next,&more)!=event_journal::Result::Ok||more)
        return CorrectionAuditResult::Unavailable;
    if(verification.conflict||verification.matches>1)return CorrectionAuditResult::Conflict;
    return verification.matches==1 ? CorrectionAuditResult::Ok : CorrectionAuditResult::Unavailable;
}
}
