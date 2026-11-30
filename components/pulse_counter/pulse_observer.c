#include "pulse_logic.h"

// Периодический сэмпл компенсирует объединение IRQ, но не подтверждает пропущенную длительность.
bool pulse_filter_observe(pulse_filter_t *filter, int64_t now_us, int level, int64_t *pulse_start_us)
{
    if (!filter->valid || now_us < filter->changed_us || (level != 0 && level != 1)) {
        filter->valid = false;
        return false;
    }
    if (level == filter->level) return pulse_filter_advance(filter, now_us, pulse_start_us);
    filter->level = level;
    filter->changed_us = now_us;
    return false;
}
