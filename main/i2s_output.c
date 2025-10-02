#include "i2s_output.h"
#include "driver/i2s.h"
#include "esp_log.h"

static const char *TAG = "I2S_OUTPUT";
static bool s_inited = false;

esp_err_t i2s_output_init(const i2s_output_config_t *cfg)
{
    if (!cfg)
        return ESP_ERR_INVALID_ARG;
    if (s_inited)
        return ESP_OK;

    i2s_config_t i2s_cfg = {
        .mode = I2S_MODE_MASTER | I2S_MODE_TX,
        .sample_rate = (int)cfg->sample_rate,
        .bits_per_sample = cfg->bits_per_sample == 16 ? I2S_BITS_PER_SAMPLE_16BIT : I2S_BITS_PER_SAMPLE_16BIT,
        .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
        .communication_format = I2S_COMM_FORMAT_STAND_I2S,
        .intr_alloc_flags = 0,
        .dma_buf_count = 6,
        .dma_buf_len = 240,
        .use_apll = false,
        .tx_desc_auto_clear = true,
        .fixed_mclk = 0};
    i2s_pin_config_t pins = {
        .bck_io_num = cfg->bck_io_num,
        .ws_io_num = cfg->ws_io_num,
        .data_out_num = cfg->data_out_num,
        .data_in_num = -1,
        .mck_io_num = -1};

    esp_err_t r;
    r = i2s_driver_install(I2S_NUM_0, &i2s_cfg, 0, NULL);
    if (r != ESP_OK)
    {
        ESP_LOGE(TAG, "i2s_driver_install failed: %d", r);
        return r;
    }
    r = i2s_set_pin(I2S_NUM_0, &pins);
    if (r != ESP_OK)
    {
        ESP_LOGE(TAG, "i2s_set_pin failed: %d", r);
        i2s_driver_uninstall(I2S_NUM_0);
        return r;
    }
    r = i2s_set_clk(I2S_NUM_0, cfg->sample_rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_MONO);
    if (r != ESP_OK)
    {
        ESP_LOGE(TAG, "i2s_set_clk failed: %d", r);
        i2s_driver_uninstall(I2S_NUM_0);
        return r;
    }

    s_inited = true;
    ESP_LOGI(TAG, "I2S TX init ok: %lu Hz, %u-bit, ch=%u", (unsigned long)cfg->sample_rate, cfg->bits_per_sample, cfg->channels);
    return ESP_OK;
}

esp_err_t i2s_output_write(const void *data, size_t bytes, uint32_t timeout_ms)
{
    if (!s_inited || !data || bytes == 0)
        return ESP_ERR_INVALID_STATE;
    size_t written = 0;
    esp_err_t r = i2s_write(I2S_NUM_0, data, bytes, &written, pdMS_TO_TICKS(timeout_ms));
    return (r == ESP_OK && written == bytes) ? ESP_OK : ESP_FAIL;
}

void i2s_output_deinit(void)
{
    if (!s_inited)
        return;
    i2s_driver_uninstall(I2S_NUM_0);
    s_inited = false;
}
