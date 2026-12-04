#pragma once
#include "meter_correction.h"
#include <string>

namespace meter {
bool parse_correction_command(const std::string& content_type,const std::string& body,const char* device_id,
                              const char* meter_id,bool require_operation_id,meter_correction_request_t* request);
struct CorrectionResponse { const char* status;const char* result; };
CorrectionResponse correction_response(meter_correction_decision_t decision);
}
