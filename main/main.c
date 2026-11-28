#include <inttypes.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *const kLogTag = "test_pulse";
static const gpio_num_t kTestLedGpio = GPIO_NUM_5;
static const TickType_t kPulseOnDuration = pdMS_TO_TICKS(333);
static const TickType_t kPulseOffDuration = pdMS_TO_TICKS(667);
static const uint32_t kPulseTaskStackSize = 2048;
static const UBaseType_t kPulseTaskPriority = 5;

static void pulse_generator_task(void *argument)
{
    uint32_t pulse_count = 0;

    while (true) {
        gpio_set_level(kTestLedGpio, 1);
        vTaskDelay(kPulseOnDuration);

        gpio_set_level(kTestLedGpio, 0);
        ++pulse_count;
        ESP_LOGI(kLogTag, "Generated pulse #%" PRIu32, pulse_count);
        vTaskDelay(kPulseOffDuration);
    }
}

void app_main(void)
{
    const gpio_config_t test_led_config = {
        .pin_bit_mask = 1ULL << kTestLedGpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&test_led_config));
    ESP_ERROR_CHECK(gpio_set_level(kTestLedGpio, 0));

    ESP_LOGI(kLogTag, "Starting GPIO%d test pulse generator", kTestLedGpio);
    xTaskCreate(pulse_generator_task, "pulse_generator", kPulseTaskStackSize, NULL,
                kPulseTaskPriority, NULL);
}
