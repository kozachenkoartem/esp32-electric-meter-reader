#include "meter_correction_command.hpp"
#include <openssl/sha.h>
#include <cassert>
#include <cstring>

extern "C" int mbedtls_sha256(const unsigned char* input,size_t size,unsigned char output[32],int is224)
{
    return !is224&&SHA256(input,size,output) ? 0 : -1;
}

int main()
{
    const std::string body=R"({"kind":"reading","reading_kwh":"12,345678","impulses_per_kwh":"1600","revision":"7","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})";
    meter_correction_request_t request{};
    assert(meter::parse_correction_command("application/json",body,"meter","main",false,&request));
    assert(request.kind==METER_CORRECTION_READING&&request.requested_mwh==12345678&&request.requested_k==1600&&request.expected_revision==7);
    const std::string id=request.operation_id;
    const auto signed_body=body.substr(0,body.size()-1)+",\"operation_id\":\""+id+"\"}";
    assert(meter::parse_correction_command("application/json",signed_body,"meter","main",true,&request));
    assert(!meter::parse_correction_command("application/json",body,"meter","main",true,&request));
    assert(!meter::parse_correction_command("text/plain",signed_body,"meter","main",true,&request));
    auto tampered=signed_body;tampered.replace(tampered.find("12,345678"),9,"12,345679");
    assert(!meter::parse_correction_command("application/json",tampered,"meter","main",true,&request));
    assert(!meter::parse_correction_command("application/json",R"({"kind":"reading","kind":"reading"})","meter","main",false,&request));
    assert(!meter::parse_correction_command("application/json",R"({"kind":"factor","reading_kwh":"1","impulses_per_kwh":"1000","revision":"0","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(meter::parse_correction_command("application/json",R"({"kind":"commission","reading_kwh":"0","impulses_per_kwh":"1","revision":"0","epoch":"","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(!meter::parse_correction_command("application/json",R"({"kind":"commission","reading_kwh":"0","impulses_per_kwh":"1000001","revision":"0","epoch":"","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(meter::parse_correction_command("application/json",R"({"kind":"factor","reading_kwh":"","impulses_per_kwh":"1000000","revision":"18446744073709551615","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(request.kind==METER_CORRECTION_FACTOR&&request.requested_mwh==0&&request.expected_revision==UINT64_MAX);
    assert(!meter::parse_correction_command("application/json",R"({"kind":"factor","reading_kwh":"","impulses_per_kwh":"1000","revision":"18446744073709551616","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(!meter::parse_correction_command("application/json",R"({"kind":"reading","reading_kwh":"1.1234567","impulses_per_kwh":"1000","revision":"0","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444"})","meter","main",false,&request));
    assert(!meter::parse_correction_command("application/json",R"({"kind":"reading","reading_kwh":"1","impulses_per_kwh":"1000","revision":"0","epoch":"11111111111111111111111111111111","boot_id":"44444444444444444444444444444444","extra":"ignored"})","meter","main",false,&request));
    assert(!meter::parse_correction_command("application/json",std::string(1025,' '),"meter","main",false,&request));
    assert(!std::strcmp(meter::correction_response(METER_CORRECTION_NEW).result,"pending"));
    assert(!std::strcmp(meter::correction_response(METER_CORRECTION_REPLAY_COMPLETE).result,"complete"));
    assert(!std::strcmp(meter::correction_response(METER_CORRECTION_REPLAY_UNCERTAIN).result,"uncertain"));
    assert(!std::strcmp(meter::correction_response(METER_CORRECTION_CONFLICT).status,"409 Conflict"));
}
