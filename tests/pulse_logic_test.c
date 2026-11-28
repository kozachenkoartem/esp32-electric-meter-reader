#include <assert.h>
#include <stdint.h>

#include "pulse_logic.h"

int main(void)
{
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
