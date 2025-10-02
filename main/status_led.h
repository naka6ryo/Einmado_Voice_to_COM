#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum
    {
        STATUS_LED_OFF = 0,
        STATUS_LED_BLINK_SLOW, // 未接続・検索中
        STATUS_LED_BLINK_FAST, // 接続中
        STATUS_LED_SOLID_ON    // 接続完了
    } status_led_mode_t;

    // Initialize the status LED controller (creates task). Safe to call once.
    esp_err_t status_led_init(void);

    // Set current LED mode.
    void status_led_set_mode(status_led_mode_t mode);

    // Stop LED task and turn LED off.
    void status_led_deinit(void);

#ifdef __cplusplus
}
#endif
