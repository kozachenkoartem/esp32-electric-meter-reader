#pragma once
#include "device_web/ota_upload.hpp"
#include <memory>
#include <string>
std::unique_ptr<device_web::OtaPort> meter_ota_port();
std::string meter_ota_status_json();
bool meter_ota_confirm_baseline();
device_web::OtaUploadConfig meter_ota_upload_config();
