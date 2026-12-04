#include "meter_event_history.hpp"
#include "event_journal/esp_storage.hpp"

event_journal::Store& meter_event_store()
{
    static event_journal::EspStorage storage("audit");
    static event_journal::Store store(storage);
    return store;
}
