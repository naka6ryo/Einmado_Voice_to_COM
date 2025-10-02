#ifndef LCD_STATUS_H
#define LCD_STATUS_H

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // M5Stack Core2 向け想定のSPI TFT(ILI9341/9342系) 初期化と簡易テキスト描画
    // ピンは環境に合わせて変更可能（未接続・非対応なら初期化は失敗し、以降は無操作）

    typedef struct
    {
        int spi_host; // SPI2_HOST など（esp-idfの定数）
        int pin_sclk; // 例: 18
        int pin_mosi; // 例: 23
        int pin_cs;   // 例: 5
        int pin_dc;   // 例: 15
        int pin_rst;  // 例: 4（なければ -1）
        int pin_bl;   // バックライト（PWM制御するGPIO。なければ -1）
        int lcd_hres; // 水平解像度（例: 320）
        int lcd_vres; // 垂直解像度（例: 240）
        bool swap_xy; // 向き補正
        bool mirror_x;
        bool mirror_y;
    } lcd_status_config_t;

    esp_err_t lcd_status_init(const lcd_status_config_t *cfg);
    void lcd_status_deinit(void);

    // 状態テキストを表示（行単位）
    void lcd_status_set_line(int line, const char *text);
    // 全行クリア
    void lcd_status_clear(void);

    // 周期更新用の簡易タスク制御
    esp_err_t lcd_status_task_start(unsigned update_period_ms);
    void lcd_status_task_stop(void);

    // ローディングアニメーション（起動時などに使用）
    void lcd_status_loading_animation(unsigned duration_ms);

#ifdef __cplusplus
}
#endif

#endif // LCD_STATUS_H