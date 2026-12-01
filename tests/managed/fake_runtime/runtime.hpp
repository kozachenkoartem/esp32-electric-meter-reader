#pragma once
namespace fake_runtime {
void level(int value);
void stop();
void advance_ms(unsigned milliseconds);
void fail_next_task();
}
