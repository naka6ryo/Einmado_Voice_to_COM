#ifndef PCM_UART_STREAM_H
#define PCM_UART_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 初期化: UART0 を指定ボーレートに設定し、フレーミング付きで送出できるようにする
    // 注意: UART0 はコンソールと共有のため、ログは最小限に抑えることを推奨
    esp_err_t pcm_uart_stream_init(uint32_t baud_rate);

    // PCM 16-bit LE フレームを送出（ヘッダ 0xAA55 + 長さ uint16 + ペイロード len バイト）
    // len は 2 の倍数（16-bit 整数サンプル）を想定
    esp_err_t pcm_uart_stream_write(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif // PCM_UART_STREAM_H