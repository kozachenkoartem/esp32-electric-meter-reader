#pragma once
#include "device_web/auth_http.hpp"
#include "meter_correction.h"

namespace meter {
using CorrectionSubmit = meter_correction_decision_t (*)(const meter_correction_request_t*);
esp_err_t handle_correction(httpd_req_t* request,device_web::AuthHttp& auth,uint64_t now_ms,
                            const meter_snapshot_t& state,CorrectionSubmit submit);
}
