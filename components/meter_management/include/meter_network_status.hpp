#pragma once

#include "device_network/wifi_lifecycle.hpp"
#include "device_web/json.hpp"
#include <string>

namespace meter {
inline std::string network_status_fields(const device_network::WifiStatus& status)
{
    return std::string(",\"trial\":")+(status.trial ? "true" : "false")+
        ",\"last_trial\":"+device_web::json_quote(status.last_trial)+
        ",\"ap_closing\":"+(status.ap_closing ? "true" : "false")+
        ",\"maintenance\":"+(status.maintenance ? "true" : "false");
}
}
