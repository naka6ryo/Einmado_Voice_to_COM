// AXP192 PMU helper for M5Stack Core2
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // Enable power rails for LCD and toggle its reset via AXP192.
    // Safe to call multiple times; returns ESP_OK on success.
    esp_err_t core2_pmu_enable_lcd(void);

    // Control the onboard power LED (AXP192 LED).
    // led_on = true -> LED ON during program execution
    // led_on = false -> LED OFF
    esp_err_t core2_pmu_set_power_led(bool led_on);

#ifdef __cplusplus
}
#endif
