#include "lcd_status.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"
#include <string.h>

static const char *TAG = "LCD_STATUS";

#define MAX_LINES 8
#define MAX_LINE_CHARS 40

static esp_lcd_panel_handle_t s_panel = NULL; // unused in manual path
static esp_lcd_panel_io_handle_t s_io = NULL;
static lcd_status_config_t s_cfg;
static bool s_inited = false;
static char s_lines[MAX_LINES][MAX_LINE_CHARS + 1];
static TaskHandle_t s_task = NULL;

// 5x7の超簡易ビットマップフォント（ASCII 32..126のみ一部）省略実装
// 実用ではglcdfont等に差し替えを推奨。ここではラベル表示の最小限に留める。
// ILI9342C command set
#define ILI9342_CMD_SWRESET 0x01
#define ILI9342_CMD_SLPOUT 0x11
#define ILI9342_CMD_DISPON 0x29
#define ILI9342_CMD_CASET 0x2A
#define ILI9342_CMD_RASET 0x2B
#define ILI9342_CMD_RAMWR 0x2C
#define ILI9342_CMD_MADCTL 0x36
#define ILI9342_CMD_COLMOD 0x3A

static void draw_char(int x, int y, char c, uint16_t color)
{
    if (!s_io)
        return;
    // 矩形で簡易表示（可読性優先、実際のフォントは省略）
    // 文字コードに応じて擬似的に幅を変えるだけのダミー描画
    int w = 6, h = 10;
    uint16_t buf[6 * 10];
    for (int i = 0; i < w * h; i++)
        buf[i] = color;
    uint8_t caset[4] = {(uint8_t)(x >> 8), (uint8_t)(x & 0xFF), (uint8_t)((x + w - 1) >> 8), (uint8_t)((x + w - 1) & 0xFF)};
    uint8_t raset[4] = {(uint8_t)(y >> 8), (uint8_t)(y & 0xFF), (uint8_t)((y + h - 1) >> 8), (uint8_t)((y + h - 1) & 0xFF)};
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_CASET, caset, sizeof(caset));
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_RASET, raset, sizeof(raset));
    esp_lcd_panel_io_tx_color(s_io, ILI9342_CMD_RAMWR, buf, sizeof(buf));
}

static void draw_text_line(int line_idx, const char *text)
{
    if (!s_io)
        return;
    int x = 4;
    int y = 4 + line_idx * 12;
    // 背景消去
    uint16_t bg = 0x0000; // 黒
    uint16_t row[320];
    for (int i = 0; i < 320; i++)
        row[i] = bg;
    for (int r = 0; r < 12; r++)
    {
        uint16_t yo = y + r;
        uint8_t caset[4] = {0x00, 0x00, (uint8_t)((s_cfg.lcd_hres - 1) >> 8), (uint8_t)((s_cfg.lcd_hres - 1) & 0xFF)};
        uint8_t raset[4] = {(uint8_t)(yo >> 8), (uint8_t)(yo & 0xFF), (uint8_t)(yo >> 8), (uint8_t)(yo & 0xFF)};
        esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_CASET, caset, sizeof(caset));
        esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_RASET, raset, sizeof(raset));
        esp_lcd_panel_io_tx_color(s_io, ILI9342_CMD_RAMWR, row, s_cfg.lcd_hres * sizeof(uint16_t));
    }

    // テキスト描画（白）
    uint16_t fg = 0xFFFF;
    int cx = x;
    for (const char *p = text; *p && cx < s_cfg.lcd_hres - 8; ++p)
    {
        draw_char(cx, y, *p, fg);
        cx += 6;
    }
}

static void redraw_all(void)
{
    if (!s_io)
        return;
    // 全面を黒で塗りつぶし
    uint16_t row[320];
    for (int i = 0; i < 320; i++)
        row[i] = 0x0000;
    for (int r = 0; r < s_cfg.lcd_vres; r++)
    {
        uint8_t caset[4] = {0x00, 0x00, (uint8_t)((s_cfg.lcd_hres - 1) >> 8), (uint8_t)((s_cfg.lcd_hres - 1) & 0xFF)};
        uint8_t raset[4] = {(uint8_t)(r >> 8), (uint8_t)(r & 0xFF), (uint8_t)(r >> 8), (uint8_t)(r & 0xFF)};
        esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_CASET, caset, sizeof(caset));
        esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_RASET, raset, sizeof(raset));
        esp_lcd_panel_io_tx_color(s_io, ILI9342_CMD_RAMWR, row, s_cfg.lcd_hres * sizeof(uint16_t));
    }

    for (int i = 0; i < MAX_LINES; i++)
        draw_text_line(i, s_lines[i]);
}

esp_err_t lcd_status_init(const lcd_status_config_t *cfg)
{
    if (!cfg)
        return ESP_ERR_INVALID_ARG;
    if (s_inited)
        return ESP_OK;
    s_cfg = *cfg;

    spi_bus_config_t buscfg = {
        .sclk_io_num = s_cfg.pin_sclk,
        .mosi_io_num = s_cfg.pin_mosi,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = s_cfg.lcd_hres * 10 * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(s_cfg.spi_host, &buscfg, SPI_DMA_CH_AUTO), TAG, "spi init");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = s_cfg.pin_cs,
        .dc_gpio_num = s_cfg.pin_dc,
        .spi_mode = 0,
        .pclk_hz = 20 * 1000 * 1000,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .flags = {
            .dc_low_on_data = 0,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)s_cfg.spi_host, &io_config, &s_io), TAG, "panel io");

    // Hardware reset (if available)
    if (s_cfg.pin_rst >= 0)
    {
        gpio_config_t rst = {.pin_bit_mask = 1ULL << s_cfg.pin_rst, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&rst);
        gpio_set_level(s_cfg.pin_rst, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(s_cfg.pin_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    // Software reset and wake
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_SWRESET, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_SLPOUT, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    // 16bpp
    uint8_t colmod = 0x55; // 16-bit
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_COLMOD, &colmod, 1);
    // MADCTL (BGR + swap/mirror)
    uint8_t madctl = 0x00;
    madctl |= (1 << 3); // BGR
    if (s_cfg.swap_xy)
        madctl |= (1 << 5);
    if (s_cfg.mirror_x)
        madctl |= (1 << 6);
    if (s_cfg.mirror_y)
        madctl |= (1 << 7);
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_MADCTL, &madctl, 1);
    ESP_LOGI(TAG, "MADCTL set to 0x%02X (BGR + orientation)", madctl);
    // Display ON
    esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_DISPON, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(10));

    if (s_cfg.pin_bl >= 0)
    {
        gpio_config_t io = {.pin_bit_mask = 1ULL << s_cfg.pin_bl, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&io);
        gpio_set_level(s_cfg.pin_bl, 1);
    }

    // Quick color bars test to verify panel power/backlight
    ESP_LOGI(TAG, "Drawing color bars for display test...");
    for (int band = 0; band < 6; ++band)
    {
        uint16_t color = 0x0000;
        switch (band)
        {
        case 0:
            color = 0xF800;
            break; // Red
        case 1:
            color = 0x07E0;
            break; // Green
        case 2:
            color = 0x001F;
            break; // Blue
        case 3:
            color = 0xFFE0;
            break; // Yellow
        case 4:
            color = 0xF81F;
            break; // Magenta
        case 5:
            color = 0x07FF;
            break; // Cyan
        }
        int y0 = (s_cfg.lcd_vres / 6) * band;
        int y1 = (band == 5) ? (s_cfg.lcd_vres - 1) : ((s_cfg.lcd_vres / 6) * (band + 1) - 1);
        uint16_t row[320];
        for (int i = 0; i < 320; ++i)
            row[i] = color;
        for (int r = y0; r <= y1; ++r)
        {
            uint8_t caset[4] = {0x00, 0x00, (uint8_t)((s_cfg.lcd_hres - 1) >> 8), (uint8_t)((s_cfg.lcd_hres - 1) & 0xFF)};
            uint8_t raset[4] = {(uint8_t)(r >> 8), (uint8_t)(r & 0xFF), (uint8_t)(r >> 8), (uint8_t)(r & 0xFF)};
            esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_CASET, caset, sizeof(caset));
            esp_lcd_panel_io_tx_param(s_io, ILI9342_CMD_RASET, raset, sizeof(raset));
            esp_lcd_panel_io_tx_color(s_io, ILI9342_CMD_RAMWR, row, s_cfg.lcd_hres * sizeof(uint16_t));
        }
    }
    ESP_LOGI(TAG, "Color test completed");

    for (int i = 0; i < MAX_LINES; i++)
        s_lines[i][0] = '\0';
    redraw_all();
    s_inited = true;
    ESP_LOGI(TAG, "LCD initialized %dx%d", s_cfg.lcd_hres, s_cfg.lcd_vres);
    return ESP_OK;
}

void lcd_status_deinit(void)
{
    if (!s_inited)
        return;
    lcd_status_task_stop();
    if (s_panel)
    {
        esp_lcd_panel_del(s_panel);
        s_panel = NULL;
    }
    if (s_io)
    {
        esp_lcd_panel_io_del(s_io);
        s_io = NULL;
    }
    spi_bus_free(s_cfg.spi_host);
    s_inited = false;
}

void lcd_status_set_line(int line, const char *text)
{
    if (!s_inited || !text)
        return;
    if (line < 0 || line >= MAX_LINES)
        return;
    strncpy(s_lines[line], text, MAX_LINE_CHARS);
    s_lines[line][MAX_LINE_CHARS] = '\0';
    draw_text_line(line, s_lines[line]);
}

void lcd_status_clear(void)
{
    if (!s_inited)
        return;
    for (int i = 0; i < MAX_LINES; i++)
        s_lines[i][0] = '\0';
    redraw_all();
}

static void lcd_task(void *arg)
{
    const TickType_t period = pdMS_TO_TICKS((uint32_t)(uintptr_t)arg);
    while (1)
    {
        vTaskDelay(period);
        // 将来: メトリクスを周期更新したい場合に備え、今は再描画せず維持
    }
}

esp_err_t lcd_status_task_start(unsigned update_period_ms)
{
    if (!s_inited)
        return ESP_ERR_INVALID_STATE;
    if (s_task)
        return ESP_OK;
    if (xTaskCreate(lcd_task, "lcd_stat", 2048, (void *)(uintptr_t)update_period_ms, 4, &s_task) != pdTRUE)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void lcd_status_task_stop(void)
{
    if (s_task)
    {
        vTaskDelete(s_task);
        s_task = NULL;
    }
}
