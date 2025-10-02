#ifndef I2S_OUTPUT_H
#define I2S_OUTPUT_H

#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // 初期化: 16kHz/mono/16-bit 前提で使用可。pinsは必要に応じて設定。
    typedef struct
    {
        uint32_t sample_rate;    // 例: 16000
        uint8_t bits_per_sample; // 例: 16
        uint8_t channels;        // 1 (mono) 推奨
        int bck_io_num;          // I2S BCK ピン (未配線なら -1)
        int ws_io_num;           // I2S WS/LRCK ピン (未配線なら -1)
        int data_out_num;        // I2S DATA_OUT ピン (未配線なら -1)
    } i2s_output_config_t;

    esp_err_t i2s_output_init(const i2s_output_config_t *cfg);
    esp_err_t i2s_output_write(const void *data, size_t bytes, uint32_t timeout_ms);
    void i2s_output_deinit(void);

#ifdef __cplusplus
}
#endif

#endif // I2S_OUTPUT_H
