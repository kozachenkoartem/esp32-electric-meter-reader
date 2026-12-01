#include "pulse_counter.h"
#include "runtime.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
using namespace std::chrono_literals;
std::mutex callback_mutex;
std::condition_variable callback_changed;
bool block_callback, callback_entered;
std::atomic<unsigned> delivered{0};
void accepted(int64_t) {
    std::unique_lock<std::mutex> guard(callback_mutex);
    callback_entered=true;callback_changed.notify_all();
    callback_changed.wait(guard,[]{return !block_callback;});
    ++delivered;
}
bool wait_delivered(unsigned value) {
    const auto end=std::chrono::steady_clock::now()+2s;
    while(delivered.load()!=value&&std::chrono::steady_clock::now()<end)std::this_thread::sleep_for(1ms);
    return delivered.load()==value;
}
}

int main()
{
    assert(pulse_counter_start(accepted)==ESP_OK);
    std::this_thread::sleep_for(15ms);
    {
        std::lock_guard<std::mutex> guard(callback_mutex);block_callback=true;
    }
    fake_runtime::level(0);
    {
        std::unique_lock<std::mutex> guard(callback_mutex);
        assert(callback_changed.wait_for(guard,2s,[]{return callback_entered;}));
    }
    uint32_t expired=0;
    assert(pulse_counter_pause_for_restart(5,&expired)==ESP_ERR_TIMEOUT);
    {
        std::lock_guard<std::mutex> guard(callback_mutex);block_callback=false;callback_changed.notify_all();
    }
    fake_runtime::level(1);
    assert(wait_delivered(1));
    std::this_thread::sleep_for(15ms);
    pulse_counter_snapshot_t state;
    pulse_counter_snapshot(&state);
    assert(!state.processing_paused);

    uint32_t first=0,second=0;
    assert(pulse_counter_pause_for_restart(500,&first)==ESP_OK);
    fake_runtime::level(0);std::this_thread::sleep_for(4ms);fake_runtime::level(1);
    assert(delivered.load()==1);
    pulse_counter_resume_after_failed_restart(first);
    assert(wait_delivered(2));
    std::this_thread::sleep_for(15ms);
    assert(pulse_counter_pause_for_restart(500,&second)==ESP_OK && first!=second);
    pulse_counter_resume_after_failed_restart(first);
    pulse_counter_snapshot(&state);assert(state.processing_paused);
    for(unsigned i=0;i<700;++i)fake_runtime::level(i%2);
    pulse_counter_snapshot(&state);assert(state.queue_overflows&&state.integrity_fault);
    pulse_counter_resume_after_failed_restart(second);
    std::this_thread::sleep_for(10ms);
    pulse_counter_snapshot(&state);assert(!state.processing_paused&&state.integrity_fault);
    fake_runtime::stop();
}
