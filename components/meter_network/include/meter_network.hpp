#pragma once
#include "device_network/owner.hpp"
#include "device_storage/kv.hpp"

device_network::NetworkOwner& meter_network_owner();
device_storage::KeyValueStore& meter_config_store();
