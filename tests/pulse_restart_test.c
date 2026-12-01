#include <assert.h>
#include <stdint.h>
#include "pulse_restart_control.h"

int main(void)
{
    pulse_restart_control_t control = {0};
    uint32_t first = 0, second = 0;
    assert(pulse_restart_request(&control,&first) && first);
    assert(!pulse_restart_request(&control,&second));
    pulse_restart_cancel(&control,first);
    // Позднее подтверждение отменённого запроса не останавливает приёмник.
    assert(!pulse_restart_acknowledge(&control,first));
    assert(control.phase == PULSE_RUNNING);
    assert(pulse_restart_request(&control,&second) && second != first);
    assert(!pulse_restart_acknowledge(&control,first));
    assert(pulse_restart_acknowledge(&control,second));
    assert(pulse_restart_paused(&control,second));
    pulse_restart_cancel(&control,first);
    assert(pulse_restart_paused(&control,second));
    pulse_restart_cancel(&control,second);
    assert(!pulse_restart_paused(&control,second));
    // Отмена после гонки с подтверждением тоже возвращает обработку в RUNNING.
    assert(!pulse_restart_acknowledge(&control,second));
    control.generation = UINT32_MAX;
    assert(!pulse_restart_request(&control,&first));
    assert(control.phase == PULSE_RUNNING);
    pulse_restart_cancel(&control,0);
    return 0;
}
