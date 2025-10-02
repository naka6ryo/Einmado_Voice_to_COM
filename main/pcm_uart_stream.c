#include "pcm_uart_stream.h"
#include "driver/uart.h"
#include "esp_log.h"

static const char *TAG = "PCM_UART";

// Use a dedicated UART for PCM streaming to avoid interfering with console (UART0)
#ifndef PCM_UART_NUM
#define PCM_UART_NUM UART_NUM_0
#endif

#ifndef PCM_UART_TX_IO
// Route to on-board USB-UART (COM7): UART0 TX is GPIO1 on ESP32
#define PCM_UART_TX_IO 1
#endif

// 送信用リングバッファを使わず、ライトブロックで簡潔に
esp_err_t pcm_uart_stream_init(uint32_t baud_rate)
{
    uart_config_t cfg = {
        .baud_rate = (int)baud_rate,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t r = uart_param_config(PCM_UART_NUM, &cfg);
    if (r != ESP_OK)
        return r;

    // Set pins: dedicate TX pin; no RX/RTS/CTS
    r = uart_set_pin(PCM_UART_NUM, PCM_UART_TX_IO, UART_PIN_NO_CHANGE,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (r != ESP_OK)
        return r;

    // ドライバインストール（TXバッファそこそこ、RXは最小）
    r = uart_driver_install(PCM_UART_NUM, 256, 0, 0, NULL, 0);
    if (r != ESP_OK)
        return r;

    ESP_LOGI(TAG, "UART init: num=%d, baud=%lu", (int)PCM_UART_NUM, (unsigned long)baud_rate);
    return ESP_OK;
}

esp_err_t pcm_uart_stream_write(const uint8_t *data, size_t len)
{
    if (!data || len == 0)
        return ESP_OK;
    if (len > 0xFFFF)
        return ESP_ERR_INVALID_ARG;

    uint8_t header[4];
    header[0] = 0xAA;
    header[1] = 0x55;
    header[2] = (uint8_t)(len & 0xFF);
    header[3] = (uint8_t)((len >> 8) & 0xFF);

    int n = uart_write_bytes(PCM_UART_NUM, (const char *)header, sizeof(header));
    if (n != sizeof(header))
        return ESP_FAIL;
    n = uart_write_bytes(PCM_UART_NUM, (const char *)data, (int)len);
    return (n == (int)len) ? ESP_OK : ESP_FAIL;
}
