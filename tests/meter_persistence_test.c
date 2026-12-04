#include <assert.h>
#include <stdint.h>
#include "meter_persistence.h"

int main(void)
{
    // Для 256 байт нужны 8 записей данных и консервативные 14 служебных записей.
    assert(!meter_persistence_admit(0x6000, 273, 256));
    assert(meter_persistence_admit(0x6000, 274, 256));
    // Проверка консервативного бюджета для увеличенного снимка; аппаратную GC не моделирует.
    assert(!meter_persistence_admit(0x6000, 281, 512));
    assert(meter_persistence_admit(0x6000, 282, 512));
    assert(!meter_persistence_admit(0x6000, 394, 4099));
    assert(meter_persistence_admit(0x6000, 395, 4099));
    assert(!meter_persistence_admit(0x6000, 756, 4100));
    assert(!meter_persistence_admit(0x6000, 757, 16));
    assert(!meter_persistence_admit(0x6000, 252, 1));
    assert(!meter_persistence_admit(4096, 126, 16));
    assert(!meter_persistence_admit(0x6001, 756, 16));
    assert(!meter_persistence_admit(SIZE_MAX, SIZE_MAX, SIZE_MAX));
    assert(!meter_persistence_admit(0x6000, 265, 0));
    assert(meter_persistence_admit(0x6000, 266, 0));
    return 0;
}
