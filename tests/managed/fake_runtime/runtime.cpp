#include "runtime.hpp"
extern "C" {
#include "driver/gpio.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_timer.h"
}
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono;
const auto boot = steady_clock::now();
struct Queue {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned capacity, item_size;
    std::deque<std::vector<uint8_t>> values;
};
struct Task {
    pthread_t thread;
    std::mutex mutex;
    std::condition_variable changed;
    unsigned notified = 0;
    void (*entry)(void*);
    void* arg;
    std::atomic<bool> exited{false};
};
Queue* queue;
std::vector<Task*> tasks;
thread_local Task* current_task;
std::atomic<int64_t> extra_us{0};
std::atomic<bool> fail_creation{false};
std::atomic<bool> stopping{false};
std::atomic<int> input{1};
void (*isr)(void*);
void* isr_arg;
void exit_current() { current_task->exited=true;pthread_exit(nullptr); }
Task* create_task(void (*entry)(void*),void* arg,TaskHandle_t* handle) {
    if(fail_creation.exchange(false)){if(handle)*handle=nullptr;return nullptr;}
    auto* task=new Task;task->entry=entry;task->arg=arg;
    if(handle)*handle=task;
    if(pthread_create(&task->thread,nullptr,[](void* value)->void*{
        auto* t=static_cast<Task*>(value);current_task=t;t->entry(t->arg);t->exited=true;return nullptr;
    },task)){delete task;return nullptr;}
    tasks.push_back(task);return task;
}
}

extern "C" int64_t esp_timer_get_time() { return duration_cast<microseconds>(steady_clock::now()-boot).count()+extra_us.load(); }
extern "C" esp_err_t gpio_config(const gpio_config_t*) { return ESP_OK; }
extern "C" int gpio_get_level(int) { return input.load(); }
extern "C" esp_err_t gpio_install_isr_service(int) { return ESP_OK; }
extern "C" esp_err_t gpio_isr_handler_add(int,void (*fn)(void*),void* arg) { isr=fn;isr_arg=arg;return ESP_OK; }
extern "C" esp_err_t gpio_set_intr_type(int,int) { return ESP_OK; }
extern "C" esp_err_t gpio_intr_enable(int) { return ESP_OK; }
extern "C" QueueHandle_t xQueueCreateStatic(unsigned length,unsigned size,uint8_t*,StaticQueue_t*) {
    queue=new Queue;queue->capacity=length;queue->item_size=size;return queue;
}
extern "C" BaseType_t xQueueSendFromISR(QueueHandle_t handle,const void* value,BaseType_t* woken) {
    auto* q=static_cast<Queue*>(handle);
    std::lock_guard<std::mutex> guard(q->mutex);
    if(q->values.size()>=q->capacity)return pdFALSE;
    const auto* bytes=static_cast<const uint8_t*>(value);
    q->values.emplace_back(bytes,bytes+q->item_size);*woken=pdTRUE;q->changed.notify_one();return pdPASS;
}
extern "C" BaseType_t xQueueReceive(QueueHandle_t handle,void* out,TickType_t ticks) {
    auto* q=static_cast<Queue*>(handle);
    std::unique_lock<std::mutex> guard(q->mutex);
    q->changed.wait_for(guard,milliseconds(ticks),[&]{return stopping||!q->values.empty();});
    if(stopping){guard.unlock();exit_current();}
    if(q->values.empty())return pdFALSE;
    std::memcpy(out,q->values.front().data(),q->item_size);q->values.pop_front();return pdPASS;
}
extern "C" unsigned uxQueueMessagesWaiting(QueueHandle_t handle) {
    auto* q=static_cast<Queue*>(handle);std::lock_guard<std::mutex> guard(q->mutex);return q->values.size();
}
extern "C" TaskHandle_t xTaskCreateStatic(void (*entry)(void*),const char*,unsigned,void* arg,unsigned,StackType_t*,StaticTask_t*) {
    return create_task(entry,arg,nullptr);
}
extern "C" BaseType_t xTaskCreate(void (*entry)(void*),const char*,unsigned,void* arg,unsigned,TaskHandle_t* handle) { return create_task(entry,arg,handle) ? pdPASS : pdFALSE; }
extern "C" void vTaskDelete(TaskHandle_t) { exit_current(); }
extern "C" void xTaskNotifyGive(TaskHandle_t handle) {
    auto* t=static_cast<Task*>(handle);assert(!t->exited);std::lock_guard<std::mutex> guard(t->mutex);++t->notified;t->changed.notify_one();
}
extern "C" unsigned ulTaskNotifyTake(BaseType_t clear,TickType_t ticks) {
    auto* t=current_task;std::unique_lock<std::mutex> guard(t->mutex);
    const auto ready=[&]{return stopping||t->notified;};
    if(ticks==portMAX_DELAY)t->changed.wait(guard,ready);else t->changed.wait_for(guard,milliseconds(ticks),ready);
    if(stopping){guard.unlock();exit_current();}
    unsigned result=t->notified;if(clear)t->notified=0;else if(t->notified)--t->notified;return result;
}
extern "C" void vTaskDelay(TickType_t ticks) { std::this_thread::sleep_for(milliseconds(ticks)); }
void fake_runtime::level(int value) { input.store(value);isr(isr_arg); }
void fake_runtime::stop() {
    if(queue){std::lock_guard<std::mutex> guard(queue->mutex);stopping=true;queue->changed.notify_all();}else stopping=true;
    for(auto* task:tasks){std::lock_guard<std::mutex> guard(task->mutex);task->changed.notify_all();}
    for(auto* task:tasks){pthread_join(task->thread,nullptr);delete task;}
    tasks.clear();delete queue;
}
void fake_runtime::advance_ms(unsigned milliseconds) {
    extra_us.fetch_add(static_cast<int64_t>(milliseconds)*1000);
    for(auto* task:tasks){std::lock_guard<std::mutex> guard(task->mutex);++task->notified;task->changed.notify_one();}
}
void fake_runtime::fail_next_task() { fail_creation=true; }
