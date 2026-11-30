#include <assert.h>
#include <stdint.h>

#include "pulse_logic.h"

int main(void)
{
    const pulse_filter_config_t config = {1000, 3000, 10000};
    pulse_filter_t filter;
    int64_t start;
    // Последний IRQ может объединиться с дребезгом. Поздний сэмпл не доказывает длительность прежнего уровня.
    pulse_filter_init(&filter, config, 0, 1);
    assert(!pulse_filter_observe(&filter, 3000, 1, &start));
    assert(!pulse_filter_observe(&filter, 10000, 0, &start));
    assert(pulse_filter_observe(&filter, 11000, 0, &start));
    assert(start == 10000);
    assert(!pulse_filter_observe(&filter, 15000, 1, &start));
    assert(!pulse_filter_observe(&filter, 18000, 1, &start));
    assert(!pulse_filter_observe(&filter, 60000, 0, &start));
    assert(pulse_filter_observe(&filter, 61000, 0, &start));
    pulse_filter_init(&filter, config, 0, 1);
    assert(!pulse_filter_observe(&filter, 3000, 1, &start));
    assert(!pulse_filter_observe(&filter, 10000, 0, &start));
    assert(!pulse_filter_observe(&filter, 11000, 1, &start));
    assert(!pulse_filter_observe(&filter, 20000, 1, &start));
    pulse_filter_init(&filter, config, 0, 1);
    assert(!pulse_filter_edge(&filter, 10000, 0, &start));
    assert(!pulse_filter_edge(&filter, 10006, 1, &start));
    assert(!pulse_filter_edge(&filter, 10012, 0, &start));
    assert(!pulse_filter_advance(&filter, 11011, &start));
    assert(pulse_filter_advance(&filter, 11012, &start));
    assert(start == 10012);
    assert(!pulse_filter_edge(&filter, 15000, 1, &start));
    assert(!pulse_filter_edge(&filter, 15006, 0, &start));
    assert(!pulse_filter_advance(&filter, 17000, &start));
    assert(!pulse_filter_edge(&filter, 20000, 1, &start));
    assert(!pulse_filter_edge(&filter, 60000, 0, &start));
    assert(pulse_filter_advance(&filter, 61000, &start));
    assert(start == 60000);

    // Все частоты стенда: фильтр не получает ни частоту, ни метки генератора.
    const unsigned rates[] = {1000, 5000, 10000, 15000, 18400, 20000};
    for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); ++r) {
      for (int width = 10000; width <= 20000; width += 5000) {
        pulse_filter_init(&filter, config, 0, 1);
        unsigned pulses = 0;
        for (int i = 0; i < 1000; ++i) {
            int64_t t = 10000 + (int64_t)((uint64_t)i * 1000000000ULL / rates[r]);
            pulses += pulse_filter_edge(&filter, t, 0, &start);
            pulses += pulse_filter_edge(&filter, t + 5, 0, &start);
            pulses += pulse_filter_advance(&filter, t + 1000, &start);
            pulses += pulse_filter_edge(&filter, t + width, 1, &start);
            pulses += pulse_filter_edge(&filter, t + width + 6, 0, &start);
            pulses += pulse_filter_edge(&filter, t + width + 12, 1, &start);
        }
        assert(pulses == 1000);
      }
    }
    pulse_filter_init(&filter, config, 0, 0);
    assert(!pulse_filter_advance(&filter, 100000, &start));
    assert(!pulse_filter_edge(&filter, 100001, 1, &start));
    assert(!pulse_filter_edge(&filter, 104001, 0, &start));
    assert(pulse_filter_edge(&filter, 106001, 1, &start));
    assert(start == 104001);

    // Короткий LOW не принимается, длительный LOW даёт только один импульс.
    pulse_filter_init(&filter, config, 0, 1);
    assert(!pulse_filter_edge(&filter, 10000, 0, &start));
    assert(!pulse_filter_edge(&filter, 10999, 1, &start));
    assert(!pulse_filter_edge(&filter, 20000, 0, &start));
    assert(pulse_filter_advance(&filter, 21000, &start));
    assert(!pulse_filter_advance(&filter, 5000000, &start));

    // Новый LOW до устойчивого HIGH не является новой вспышкой.
    assert(!pulse_filter_edge(&filter, 5000001, 1, &start));
    assert(!pulse_filter_edge(&filter, 5003000, 0, &start));
    assert(!pulse_filter_advance(&filter, 5005000, &start));

    // Граница повторного разрешения HIGH и минимального защитного интервала.
    pulse_filter_init(&filter, config, 0, 1);
    assert(!pulse_filter_edge(&filter, 10000, 0, &start));
    assert(pulse_filter_edge(&filter, 11000, 1, &start));
    assert(!pulse_filter_edge(&filter, 14000, 0, &start));
    assert(!pulse_filter_advance(&filter, 15000, &start));
    assert(!pulse_filter_edge(&filter, 16000, 1, &start));
    assert(!pulse_filter_edge(&filter, 20000, 0, &start));
    assert(pulse_filter_advance(&filter, 21000, &start));

    // За пределами 32-битного микросекундного диапазона состояние сохраняется.
    const int64_t large_time = INT64_MAX - 100000;
    pulse_filter_init(&filter, config, large_time, 1);
    assert(!pulse_filter_edge(&filter, large_time + 10000, 0, &start));
    assert(pulse_filter_advance(&filter, large_time + 11000, &start));
    assert(start == large_time + 10000);

    // Нарушение порядка времени делает результат явно недействительным.
    pulse_filter_init(&filter, config, 10000, 1);
    assert(!pulse_filter_edge(&filter, 9999, 0, &start));
    assert(!filter.valid);
    pulse_filter_init(&filter, (pulse_filter_config_t){0, 3000, 10000}, 0, 1);
    assert(!filter.valid);

    int64_t last_accepted_us = 0;
    int64_t delay_us = 0;

    assert(pulse_logic_accept_edge(10000, &last_accepted_us, 10000));
    assert(!pulse_logic_accept_edge(19999, &last_accepted_us, 10000));
    assert(pulse_logic_accept_edge(20000, &last_accepted_us, 10000));
    assert(pulse_logic_match_generated(150000, 0, 150000, &delay_us));
    assert(delay_us == 150000);
    assert(!pulse_logic_match_generated(150001, 0, 150000, &delay_us));
    assert(!pulse_logic_match_generated(9999, 10000, 150000, &delay_us));

    return 0;
}
