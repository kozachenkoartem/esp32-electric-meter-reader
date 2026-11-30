#include "pulse_logic.h"

void pulse_filter_init(pulse_filter_t *filter, pulse_filter_config_t config, int64_t now_us, int level)
{
    *filter = (pulse_filter_t){
        .config = config,
        .changed_us = now_us,
        .level = level,
        .valid = now_us >= 0 && (level == 0 || level == 1) &&
                 config.low_stable_us > 0 && config.high_stable_us > 0 && config.minimum_start_us > 0,
    };
}

bool pulse_filter_advance(pulse_filter_t *filter, int64_t now_us, int64_t *pulse_start_us)
{
    if (!filter->valid || now_us < filter->changed_us) {
        filter->valid = false;
        return false;
    }
    const int64_t duration = now_us - filter->changed_us;
    if (filter->level) {
        if (duration >= filter->config.high_stable_us) filter->armed = true;
    } else if (filter->armed && duration >= filter->config.low_stable_us) {
        filter->armed = false;
        if (!filter->have_pulse || filter->changed_us - filter->last_start_us >= filter->config.minimum_start_us) {
            filter->have_pulse = true;
            filter->last_start_us = filter->changed_us;
            *pulse_start_us = filter->changed_us;
            return true;
        }
    }
    return false;
}

bool pulse_filter_edge(pulse_filter_t *filter, int64_t now_us, int level, int64_t *pulse_start_us)
{
    const bool accepted = pulse_filter_advance(filter, now_us, pulse_start_us);
    if (level != 0 && level != 1) filter->valid = false;
    if (filter->level != level) {
        filter->changed_us = now_us;
        filter->level = level;
    }
    return accepted;
}

bool pulse_logic_accept_edge(int64_t timestamp_us, int64_t *last_accepted_us, int64_t minimum_interval_us)
{
    if (*last_accepted_us && timestamp_us - *last_accepted_us < minimum_interval_us) return false;
    *last_accepted_us = timestamp_us;
    return true;
}

bool pulse_logic_match_generated(int64_t received_us, int64_t generated_us, int64_t maximum_delay_us, int64_t *delay_us)
{
    const int64_t delay = received_us - generated_us;
    if (delay < 0 || delay > maximum_delay_us) return false;
    *delay_us = delay;
    return true;
}
