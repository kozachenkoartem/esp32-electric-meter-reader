#pragma once

#include "meter_correction.h"

namespace meter {
bool correction_operation_id(const char* device_id,const char* meter_id,const meter_correction_request_t& request,
                             char output[METER_EPOCH_BYTES]);
}
