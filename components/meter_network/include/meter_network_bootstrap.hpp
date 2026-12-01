#pragma once
#include "device_network/settings.hpp"

namespace meter {
inline device_network::SettingsResult bootstrap_network_settings(device_network::NetworkSettings& settings,bool* configured)
{
    using Result=device_network::SettingsResult;
    *configured=false;
    device_network::WifiCredentials wifi;
    const auto loaded=settings.load_wifi(&wifi);
    if(loaded!=Result::Ok&&loaded!=Result::NotFound)return loaded;
    *configured=loaded==Result::Ok;
    std::string password;bool stored=false;
    const auto ap=settings.load_ap_password(&password,&stored);
    if(ap!=Result::Ok)return ap;
    if(!device_network::valid_ap_password(password))return Result::Corrupt;
    // Сохраняем bootstrap AP-пароль, чтобы следующие OTA-образы не зависели от секрета в sdkconfig.
    return stored ? Result::Ok : settings.save_ap_password(password);
}
}
