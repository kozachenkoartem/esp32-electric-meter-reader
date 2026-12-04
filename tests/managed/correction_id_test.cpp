#include "meter_correction_id.hpp"
#include <openssl/sha.h>
#include <cassert>
#include <cstring>

extern "C" int mbedtls_sha256(const unsigned char* input,size_t size,unsigned char output[32],int is224)
{
    if(is224)return -1;
    return SHA256(input,size,output) ? 0 : -1;
}
int main()
{
    meter_correction_request_t request{};
    request.kind=METER_CORRECTION_READING;request.requested_mwh=2000;request.requested_k=1600;
    std::strcpy(request.expected_epoch,"11111111111111111111111111111111");
    std::strcpy(request.expected_boot_id,"44444444444444444444444444444444");
    char first[METER_EPOCH_BYTES],second[METER_EPOCH_BYTES];
    assert(meter::correction_operation_id("meter","main",request,first));
    assert(std::strcmp(first,"6b52e6e5f2790ee3dae14fae77f39137")==0);
    assert(meter::correction_operation_id("meter","main",request,second)&&std::strcmp(first,second)==0);
    ++request.requested_mwh;
    assert(meter::correction_operation_id("meter","main",request,second)&&std::strcmp(first,second)!=0);
    request.kind=METER_CORRECTION_FACTOR;
    assert(!meter::correction_operation_id("meter","main",request,second));
    request.kind=METER_CORRECTION_READING;
    assert(!meter::correction_operation_id("bad/id","main",request,second));
}
