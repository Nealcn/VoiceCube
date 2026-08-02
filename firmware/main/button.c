/**
 * @file button.c
 * @brief GPIO falling-edge ISR → wakes dedicated task for debounce + callback.
 * Supports PRESS_DOWN, PRESS_UP, DOUBLE_CLICK, and duration tracking.
 */
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "button.h"
#include "board_config.h"

static const char *TAG = "button";
static button_cb_t s_cb = NULL;
static SemaphoreHandle_t s_sem = NULL;
static TaskHandle_t s_task = NULL;
static int64_t s_press_start_us = 0;  // 0 = not pressed

static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(s_sem, &wake);
    if (wake) portYIELD_FROM_ISR();
}

static void button_task(void *arg)
{
    (void)arg;

    // Configure GPIO falling-edge interrupt
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&cfg);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(BOARD_BUTTON_PIN, gpio_isr_handler, NULL);

    ESP_LOGI(TAG, "ready GPIO%d", BOARD_BUTTON_PIN);

    while (1) {
        // Wait for ISR to signal a potential press
        xSemaphoreTake(s_sem, portMAX_DELAY);

        // Level-based recovery: an edge that arrived while the task was
        // busy (previous press callback / debounce) may have been swallowed.
        // If the button is held, process the press now instead of waiting
        // for the next falling edge — which never comes while held. No
        // drain: a stale semaphore count only causes a redundant check.
        if (gpio_get_level(BOARD_BUTTON_PIN) == 0) {

        // Debounce: wait 50ms then re-check
        vTaskDelay(pdMS_TO_TICKS(50));

        if (gpio_get_level(BOARD_BUTTON_PIN) == 0) {
            // Still LOW — confirmed press
            s_press_start_us = esp_timer_get_time();
            ESP_LOGI(TAG, "PRESS_DOWN");
            if (s_cb) s_cb(BUTTON_EVENT_PRESS_DOWN, 0);

            // Wait for release (poll with delay, max 60s to prevent stuck)
            int64_t press_start = esp_timer_get_time();
            while (gpio_get_level(BOARD_BUTTON_PIN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(10));
                if ((esp_timer_get_time() - press_start) > 60000000) { // 60s
                    ESP_LOGW(TAG, "button held too long, forcing release");
                    break;
                }
            }

            // Button released
            uint32_t duration_ms = (uint32_t)((esp_timer_get_time() - s_press_start_us) / 1000);
            s_press_start_us = 0;
            ESP_LOGI(TAG, "PRESS_UP duration=%u ms", duration_ms);
            if (s_cb) s_cb(BUTTON_EVENT_PRESS_UP, duration_ms);
            // NOTE: no double-click detection. The 300ms double-click window
            // swallowed a second press that was actually the start of a new
            // recording (rapid dictation), leaving the device stuck on 识别中.
            // Every press is a recording; "cancel" = press while WAITING_ASR.
        }
        }
    }
}

esp_err_t button_init(button_cb_t cb)
{
    ESP_RETURN_ON_FALSE(cb, ESP_ERR_INVALID_ARG, TAG, "cb required");
    s_cb = cb;

    s_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_sem, ESP_ERR_NO_MEM, TAG, "semaphore");

    BaseType_t ok = xTaskCreate(button_task, "btn", 8192, NULL, 7, &s_task);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");

    return ESP_OK;
}

uint32_t button_get_press_duration_ms(void)
{
    if (s_press_start_us == 0) return 0;
    return (uint32_t)((esp_timer_get_time() - s_press_start_us) / 1000);
}

bool button_is_pressed(void)
{
    return gpio_get_level(BOARD_BUTTON_PIN) == 0;
}

void button_deinit(void) { s_cb = NULL; }
