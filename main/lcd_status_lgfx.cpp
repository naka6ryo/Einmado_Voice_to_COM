#include "lcd_status.h"
#include "axp192_core2.h"
#include <M5GFX.h>
#include "lgfx/v1/panel/Panel_ILI9342.hpp"
#include "esp_log.h"
#include "driver/gpio.h"
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "LCD_STATUS";

// Explicit LovyanGFX configuration using SPI+ILI9342 to avoid board preset mismatches
static lgfx::LGFX_Device s_gfx;
static lgfx::Bus_SPI s_bus;
static lgfx::Panel_ILI9342 s_panel;
static bool s_inited = false;
static lcd_status_config_t s_cfg;

esp_err_t lcd_status_init(const lcd_status_config_t *cfg)
{
    if (!cfg)
        return ESP_ERR_INVALID_ARG;
    if (s_inited)
        return ESP_OK;
    s_cfg = *cfg;

    // Ensure PMU rails for LCD are on
    core2_pmu_enable_lcd();

    // Configure SPI bus with provided pins
    {
        auto bcfg = s_bus.config();
        bcfg.spi_host = (spi_host_device_t)cfg->spi_host; // SPI2_HOST on Core2
        bcfg.spi_mode = 0;
        bcfg.freq_write = 40000000; // 40MHz write
        bcfg.freq_read = 16000000;  // read not used but set safe
        bcfg.dma_channel = SPI_DMA_CH_AUTO;
        bcfg.pin_sclk = cfg->pin_sclk; // e.g., 18
        bcfg.pin_mosi = cfg->pin_mosi; // e.g., 23
        bcfg.pin_miso = -1;            // LCD write-only
        bcfg.pin_dc = cfg->pin_dc;     // e.g., 15
        s_bus.config(bcfg);
        s_panel.setBus(&s_bus);
    }

    // Configure panel (ILI9342C on M5Stack Core2)
    {
        auto pcfg = s_panel.config();
        pcfg.pin_cs = cfg->pin_cs;   // e.g., 5
        pcfg.pin_rst = cfg->pin_rst; // e.g., 4 (AXP can also reset)
        pcfg.pin_busy = -1;
        pcfg.panel_width = cfg->lcd_hres;  // 320
        pcfg.panel_height = cfg->lcd_vres; // 240
        pcfg.offset_x = 0;
        pcfg.offset_y = 0;
        pcfg.offset_rotation = 1; // landscape default for Core2
        pcfg.dummy_read_pixel = 8;
        pcfg.dummy_read_bits = 1;
        pcfg.readable = false;
        pcfg.invert = true; // Core2 ILI9342C needs invert
        pcfg.rgb_order = false;
        pcfg.memory_width = cfg->lcd_hres;
        pcfg.memory_height = cfg->lcd_vres;
        pcfg.bus_shared = false;
        s_panel.config(pcfg);
        s_gfx.setPanel(&s_panel);
    }

    // Initialize graphics driver
    if (!s_gfx.begin())
    {
        ESP_LOGE(TAG, "LovyanGFX begin() failed (SPI/Panel)");
        return ESP_FAIL;
    }

    // Set basic drawing options for reliable text display
    s_gfx.setColorDepth(16);
    // Landscape orientation is typical for Core2
    s_gfx.setRotation(1);

    // turn on backlight (100%) if available (no-op if not wired)
    s_gfx.setBrightness(255);
    s_gfx.setTextWrap(false);
    s_gfx.setTextColor(TFT_WHITE, TFT_BLACK);
    // Use a legible built-in font
    s_gfx.setFont(&fonts::Font2);

    // quick fill to verify
    s_gfx.fillScreen(TFT_BLACK);
    s_gfx.fillRect(0, 0, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_RED);
    s_gfx.fillRect(0, s_cfg.lcd_vres / 6, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_GREEN);
    s_gfx.fillRect(0, s_cfg.lcd_vres / 3, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_BLUE);
    s_gfx.fillRect(0, s_cfg.lcd_vres / 2, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_YELLOW);
    s_gfx.fillRect(0, s_cfg.lcd_vres * 2 / 3, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_MAGENTA);
    s_gfx.fillRect(0, s_cfg.lcd_vres * 5 / 6, s_cfg.lcd_hres, s_cfg.lcd_vres / 6, TFT_CYAN);

    ESP_LOGI(TAG, "LovyanGFX LCD initialized %dx%d (SPI pins: SCLK=%d MOSI=%d CS=%d DC=%d RST=%d)",
             s_cfg.lcd_hres, s_cfg.lcd_vres, s_cfg.pin_sclk, s_cfg.pin_mosi, s_cfg.pin_cs, s_cfg.pin_dc, s_cfg.pin_rst);
    s_inited = true;
    return ESP_OK;
}

void lcd_status_deinit(void)
{
    if (!s_inited)
        return;
    s_gfx.setBrightness(0);
    // No explicit delete needed; static object persists.
    s_inited = false;
}

void lcd_status_set_line(int line, const char *text)
{
    if (!s_inited || !text)
        return;
    int line_h = s_gfx.fontHeight() + 4;
    int y = 2 + line * line_h;
    s_gfx.fillRect(0, y - 2, s_cfg.lcd_hres, line_h, TFT_BLACK);
    s_gfx.setCursor(4, y);
    s_gfx.print(text);
}

void lcd_status_clear(void)
{
    if (!s_inited)
        return;
    s_gfx.fillScreen(TFT_BLACK);
}

esp_err_t lcd_status_task_start(unsigned update_period_ms)
{
    // Not needed with LovyanGFX for now; no background task.
    return ESP_OK;
}

void lcd_status_task_stop(void)
{
    // no-op
}

// Simple color-cycling loading animation with a progress bar
void lcd_status_loading_animation(unsigned duration_ms)
{
    if (!s_inited)
        return;

    const uint32_t start = (uint32_t)xTaskGetTickCount();
    const uint32_t duration_ticks = pdMS_TO_TICKS(duration_ms);

    static const uint32_t colors[] = {
        TFT_RED, TFT_ORANGE, TFT_YELLOW, TFT_GREEN, TFT_CYAN, TFT_BLUE, TFT_MAGENTA};
    const int ncolors = sizeof(colors) / sizeof(colors[0]);

    s_gfx.fillScreen(TFT_BLACK);
    s_gfx.setTextColor(TFT_WHITE, TFT_BLACK);
    s_gfx.setCursor(8, s_cfg.lcd_vres - 28);
    s_gfx.print("Loading...");

    while (((uint32_t)xTaskGetTickCount() - start) < duration_ticks)
    {
        uint32_t elapsed_ticks = (uint32_t)xTaskGetTickCount() - start;
        uint32_t elapsed_ms = elapsed_ticks * (1000 / configTICK_RATE_HZ);
        // progress 0..1
        float prog = duration_ms ? (float)elapsed_ms / (float)duration_ms : 1.0f;
        if (prog > 1.0f)
            prog = 1.0f;

        // color changes every ~120ms
        int idx = ((int)(elapsed_ms / 120)) % ncolors;
        uint32_t col = colors[idx];

        // progress bar at bottom
        int bar_h = 12;
        int bar_y = s_cfg.lcd_vres - bar_h - 8;
        int bar_w = (int)(s_cfg.lcd_hres * prog);
        // clear bar area
        s_gfx.fillRect(0, bar_y, s_cfg.lcd_hres, bar_h, TFT_DARKGREY);
        // filled part with changing color
        s_gfx.fillRect(0, bar_y, bar_w, bar_h, col);

        // subtle moving highlight
        int hl_x = (bar_w - 20);
        if (hl_x > 0)
            s_gfx.fillRect(hl_x, bar_y, 20, bar_h, TFT_WHITE);

        vTaskDelay(pdMS_TO_TICKS(30));
    }

    // final clear of progress bar area
    int bar_h = 12;
    int bar_y = s_cfg.lcd_vres - bar_h - 8;
    s_gfx.fillRect(0, bar_y, s_cfg.lcd_hres, bar_h, TFT_BLACK);
}
