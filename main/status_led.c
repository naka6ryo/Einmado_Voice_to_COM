#include "status_led.h"
#include "axp192_core2.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "STATUS_LED";

static TaskHandle_t s_led_task = NULL;
static SemaphoreHandle_t s_mode_mtx = NULL;
static status_led_mode_t s_mode = STATUS_LED_OFF;

static void status_led_apply(bool on)
{
    // Use AXP192 power LED
    core2_pmu_set_power_led(on);
}

static void status_led_task(void *arg)
{
    (void)arg;
    status_led_mode_t last_mode = STATUS_LED_OFF;
    TickType_t last_wake = xTaskGetTickCount();

    while (1)
    {
        status_led_mode_t mode;
        if (s_mode_mtx && xSemaphoreTake(s_mode_mtx, pdMS_TO_TICKS(10)) == pdTRUE)
        {
            mode = s_mode;
            xSemaphoreGive(s_mode_mtx);
        }
        else
        {
            mode = s_mode;
        }

        if (mode != last_mode)
        {
            // On mode change, ensure a clean state
            if (mode == STATUS_LED_SOLID_ON)
            {
                status_led_apply(true);
            }
            else if (mode == STATUS_LED_OFF)
            {
                status_led_apply(false);
            }
            last_mode = mode;
        }

        switch (mode)
        {
        case STATUS_LED_OFF:
            // LED remains off
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(200));
            break;
        case STATUS_LED_BLINK_SLOW:
        {
            status_led_apply(true);
            vTaskDelay(pdMS_TO_TICKS(400));
            status_led_apply(false);
            vTaskDelay(pdMS_TO_TICKS(400));
            break;
        }
        case STATUS_LED_BLINK_FAST:
        {
            status_led_apply(true);
            vTaskDelay(pdMS_TO_TICKS(150));
            status_led_apply(false);
            vTaskDelay(pdMS_TO_TICKS(150));
            break;
        }
        case STATUS_LED_SOLID_ON:
            // Keep it on, sleep a bit
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(500));
            break;
        }
    }
}

esp_err_t status_led_init(void)
{
    if (!s_mode_mtx)
    {
        s_mode_mtx = xSemaphoreCreateMutex();
        if (!s_mode_mtx)
            return ESP_ERR_NO_MEM;
    }

    if (!s_led_task)
    {
        BaseType_t ok = xTaskCreate(status_led_task, TAG, 2048, NULL, 5, &s_led_task);
        if (ok != pdPASS)
            return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void status_led_set_mode(status_led_mode_t mode)
{
    if (s_mode_mtx && xSemaphoreTake(s_mode_mtx, pdMS_TO_TICKS(50)) == pdTRUE)
    {
        s_mode = mode;
        xSemaphoreGive(s_mode_mtx);
    }
    else
    {
        s_mode = mode;
    }
}

void status_led_deinit(void)
{
    if (s_led_task)
    {
        vTaskDelete(s_led_task);
        s_led_task = NULL;
    }
    if (s_mode_mtx)
    {
        vSemaphoreDelete(s_mode_mtx);
        s_mode_mtx = NULL;
    }
    status_led_apply(false);
}
