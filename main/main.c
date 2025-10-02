#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_chip_info.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Bluetooth includes
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_client_api.h"

#include "bluetooth_hfp_handler.h"
#include "usb_audio_handler.h"
#include "i2s_output.h"
#include "pcm_uart_stream.h"
#include "lcd_status.h"
#include "driver/spi_master.h"
#include "axp192_core2.h"
#include "status_led.h"

// I2S ミラー出力を使う場合は 1 に設定（Core2→S3 受け渡し用）
#ifndef ENABLE_I2S_MIRROR
#define ENABLE_I2S_MIRROR 1
#endif

// UART でPCMをストリーミング（Unity等で直接受信）
#ifndef ENABLE_UART_PCM_STREAM
#define ENABLE_UART_PCM_STREAM 1
#endif

#ifndef UART_STREAM_BAUD
#define UART_STREAM_BAUD 921600
#endif

// 配線に合わせて調整（未配線なら -1）
#ifndef I2S_BCK_IO
#define I2S_BCK_IO 26
#endif
#ifndef I2S_WS_IO
#define I2S_WS_IO 25
#endif
#ifndef I2S_DOUT_IO
#define I2S_DOUT_IO 22
#endif

static const char *TAG = "BLUETOOTH_USB_BRIDGE";

// Audio callback function for HFP
static void audio_callback(uint8_t *data, size_t len)
{
    // Forward audio data from Bluetooth headset microphone to USB
    if (usb_audio_get_state() == USB_AUDIO_STATE_STREAMING)
    {
        esp_err_t ret = usb_audio_write((const uint8_t *)data, len, 100); // 100ms timeout
        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "Failed to write audio to USB: %s", esp_err_to_name(ret));
        }
    }

    // I2S ミラー（有効時）
    if (ENABLE_I2S_MIRROR)
    {
        (void)i2s_output_write(data, len, 10);
    }

    // UART PCM ストリーム（有効時）
    if (ENABLE_UART_PCM_STREAM)
    {
        (void)pcm_uart_stream_write(data, len);
    }
}

// Bluetooth initialization function
static void bluetooth_init(void)
{
    ESP_LOGI(TAG, "Initializing Bluetooth and HFP...");

    // Initialize HFP handler with audio callback (this will initialize the full Bluetooth stack)
    hfp_config_t hfp_config = {
        .audio_callback = audio_callback};

    esp_err_t ret_hfp = hfp_handler_init(&hfp_config);
    if (ret_hfp != ESP_OK)
    {
        ESP_LOGE(TAG, "HFP handler init failed: %s", esp_err_to_name(ret_hfp));
        return;
    }

    // Start HFP handler
    ret_hfp = hfp_handler_start();
    if (ret_hfp != ESP_OK)
    {
        ESP_LOGE(TAG, "HFP handler start failed: %s", esp_err_to_name(ret_hfp));
        return;
    }

    ESP_LOGI(TAG, "Bluetooth and HFP initialized successfully");
}

// Simple demo implementation
void app_main(void)
{
    // Disable all logs to avoid mixing with UART0 PCM stream
    esp_log_level_set("*", ESP_LOG_NONE);

    // Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_LOGI(TAG, "NVS initialized");

    // Enable Core2 PMU rails for LCD and ensure power LED stays ON during program execution
    if (core2_pmu_enable_lcd() == ESP_OK)
    {
        core2_pmu_set_power_led(true);
    }

    // Start status LED task (defaults to OFF)
    status_led_init();
    status_led_set_mode(STATUS_LED_BLINK_SLOW); // boot: treat as searching

    // Initialize UART PCM stream (COM7 on UART0)
    if (ENABLE_UART_PCM_STREAM)
    {
        if (pcm_uart_stream_init(UART_STREAM_BAUD) != ESP_OK)
        {
            // Keep silent: no logs
        }
    }

    // LCD 初期化（M5Stack Core2のSPI配線に合わせて適宜変更）
    lcd_status_config_t lcd_cfg = {
        .spi_host = SPI2_HOST,
        .pin_sclk = 18,
        .pin_mosi = 23,
        .pin_cs = 5,
        .pin_dc = 15,
        .pin_rst = 4,
        .pin_bl = 32,
        .lcd_hres = 320,
        .lcd_vres = 240,
        .swap_xy = false,
        .mirror_x = false,
        .mirror_y = false,
    };
    if (lcd_status_init(&lcd_cfg) == ESP_OK)
    {
        lcd_status_set_line(0, "BT-USB Audio Bridge");
        lcd_status_set_line(1, "Init... NVS");
        // Show a short loading animation at startup (~1.2s)
        lcd_status_loading_animation(1200);
    }

    // Initialize USB Audio
    usb_audio_config_t usb_config = {
        .sample_rate = 16000,  // 16kHz for voice
        .channels = 1,         // Mono
        .bits_per_sample = 16, // 16-bit
        .buffer_size = 1024    // 1KB buffer
    };

    ret = usb_audio_init(&usb_config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "USB Audio init failed: %s", esp_err_to_name(ret));
        lcd_status_set_line(2, "USB: init FAIL");
    }
    else
    {
        ESP_LOGI(TAG, "USB Audio initialized");
        lcd_status_set_line(2, "USB: initialized");

        // Start USB audio streaming
        ret = usb_audio_start();
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "USB Audio start failed: %s", esp_err_to_name(ret));
            lcd_status_set_line(2, "USB: start FAIL");
        }
        else
        {
            ESP_LOGI(TAG, "USB Audio streaming started");
            lcd_status_set_line(2, "USB: streaming");
        }
    }

    // Initialize Bluetooth
    lcd_status_set_line(1, "Init... BT/HFP");
    bluetooth_init();
    lcd_status_set_line(1, "BT/HFP: ready");

    // I2S ミラーを初期化（USB/BT 初期化後でもOK）
    if (ENABLE_I2S_MIRROR)
    {
        i2s_output_config_t i2s_cfg = {
            .sample_rate = usb_config.sample_rate,
            .bits_per_sample = usb_config.bits_per_sample,
            .channels = usb_config.channels,
            .bck_io_num = I2S_BCK_IO,
            .ws_io_num = I2S_WS_IO,
            .data_out_num = I2S_DOUT_IO,
        };
        if (i2s_output_init(&i2s_cfg) == ESP_OK)
        {
            ESP_LOGI(TAG, "I2S mirror enabled (BCK=%d, WS=%d, DOUT=%d)", I2S_BCK_IO, I2S_WS_IO, I2S_DOUT_IO);
        }
        else
        {
            ESP_LOGW(TAG, "I2S mirror init failed");
            lcd_status_set_line(3, "I2S: init FAIL");
        }
    }

    ESP_LOGI(TAG, "System initialized successfully");
    ESP_LOGI(TAG, "Core2 will actively search for HFP-capable audio devices");
    ESP_LOGI(TAG, "Device name: ESP32-Core2-AudioBridge");
    ESP_LOGI(TAG, "Scanning for any HFP/HSP compatible Bluetooth devices...");

    // Main loop
    int counter = 0;
    while (1)
    {
        // Get current states
        hfp_state_t hfp_state = hfp_handler_get_state();
        usb_audio_state_t usb_state = usb_audio_get_state();

        const char *hfp_state_str = "UNKNOWN";
        switch (hfp_state)
        {
        case HFP_STATE_DISCONNECTED:
            hfp_state_str = "DISCONNECTED";
            break;
        case HFP_STATE_CONNECTING:
            hfp_state_str = "CONNECTING";
            break;
        case HFP_STATE_CONNECTED:
            hfp_state_str = "CONNECTED";
            break;
        case HFP_STATE_AUDIO_CONNECTED:
            hfp_state_str = "AUDIO_CONNECTED";
            break;
        case HFP_STATE_ERROR:
            hfp_state_str = "ERROR";
            break;
        }

        const char *usb_state_str = "UNKNOWN";
        switch (usb_state)
        {
        case USB_AUDIO_STATE_DISCONNECTED:
            usb_state_str = "DISCONNECTED";
            break;
        case USB_AUDIO_STATE_CONNECTED:
            usb_state_str = "CONNECTED";
            break;
        case USB_AUDIO_STATE_STREAMING:
            usb_state_str = "STREAMING";
            break;
        case USB_AUDIO_STATE_ERROR:
            usb_state_str = "ERROR";
            break;
        }

        ESP_LOGI(TAG, "=== Status Report ===");
        ESP_LOGI(TAG, "Uptime: %d seconds", counter);
        ESP_LOGI(TAG, "Bluetooth HFP: %s", hfp_state_str);
        ESP_LOGI(TAG, "USB Audio: %s", usb_state_str);

        // LCD status lines
        char line0[32];
        snprintf(line0, sizeof(line0), "BT: %s", hfp_state_str);
        lcd_status_set_line(0, line0);

        char line1[32];
        if (hfp_handler_is_discovering())
            snprintf(line1, sizeof(line1), "PAIRING: Scanning...");
        else
            snprintf(line1, sizeof(line1), "PAIRING: Idle");
        lcd_status_set_line(1, line1);

        // Update LED pattern based on state
        if (hfp_state == HFP_STATE_DISCONNECTED)
        {
            status_led_set_mode(STATUS_LED_BLINK_SLOW);
        }
        else if (hfp_state == HFP_STATE_CONNECTING)
        {
            status_led_set_mode(STATUS_LED_BLINK_FAST);
        }
        else if (hfp_state == HFP_STATE_CONNECTED || hfp_state == HFP_STATE_AUDIO_CONNECTED)
        {
            status_led_set_mode(STATUS_LED_SOLID_ON);
        }
        else if (hfp_state == HFP_STATE_ERROR)
        {
            status_led_set_mode(STATUS_LED_OFF);
        }

        char line2[32];
        snprintf(line2, sizeof(line2), "USB: %s", usb_state_str);
        lcd_status_set_line(2, line2);

        if (hfp_state == HFP_STATE_AUDIO_CONNECTED && usb_state == USB_AUDIO_STATE_STREAMING)
        {
            ESP_LOGI(TAG, "🎤 Audio bridge active - microphone data flowing!");
            lcd_status_set_line(5, "AUDIO: ACTIVE");
        }

        // Get system information
        esp_chip_info_t chip_info;
        esp_chip_info(&chip_info);
        uint32_t free_heap = esp_get_free_heap_size();

        // LCD行の状態更新（簡易）
        char line6[32];
        snprintf(line6, sizeof(line6), "Heap:%lu", free_heap);
        lcd_status_set_line(6, line6);

        ESP_LOGI(TAG, "Free heap: %lu bytes", free_heap);
        ESP_LOGI(TAG, "Chip: %s rev %d, %d cores",
                 CONFIG_IDF_TARGET, chip_info.revision, chip_info.cores);

        vTaskDelay(pdMS_TO_TICKS(10000)); // 10 seconds
        counter += 10;
    }
}
