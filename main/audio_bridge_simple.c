#include "audio_bridge.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "AUDIO_BRIDGE";

// Audio bridge state
static struct
{
    audio_bridge_config_t config;
    bool initialized;
    bool running;
} audio_bridge = {0};

esp_err_t audio_bridge_init(const audio_bridge_config_t *config)
{
    if (audio_bridge.initialized)
    {
        ESP_LOGW(TAG, "Audio bridge already initialized");
        return ESP_OK;
    }

    if (!config)
    {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_ERR_INVALID_ARG;
    }

    // Copy configuration
    memcpy(&audio_bridge.config, config, sizeof(audio_bridge_config_t));

    ESP_LOGI(TAG, "Audio bridge initialized");
    ESP_LOGI(TAG, "Sample rate: %lu Hz, Channels: %d, Bits: %d",
             config->sample_rate, config->channels, config->bits_per_sample);

    audio_bridge.initialized = true;
    return ESP_OK;
}

esp_err_t audio_bridge_start(void)
{
    if (!audio_bridge.initialized)
    {
        ESP_LOGE(TAG, "Audio bridge not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    audio_bridge.running = true;
    ESP_LOGI(TAG, "Audio bridge started");

    return ESP_OK;
}

esp_err_t audio_bridge_stop(void)
{
    if (!audio_bridge.initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    audio_bridge.running = false;
    ESP_LOGI(TAG, "Audio bridge stopped");

    return ESP_OK;
}

esp_err_t audio_bridge_process(const uint8_t *input_data, size_t input_len,
                               uint8_t *output_data, size_t *output_len)
{
    if (!audio_bridge.initialized || !audio_bridge.running)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (!input_data || !output_data || !output_len || input_len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    // Simple pass-through processing
    size_t copy_len = (*output_len < input_len) ? *output_len : input_len;
    memcpy(output_data, input_data, copy_len);
    *output_len = copy_len;

    ESP_LOGD(TAG, "Processed %zu bytes of audio data", copy_len);

    return ESP_OK;
}

bool audio_bridge_is_running(void)
{
    return audio_bridge.initialized && audio_bridge.running;
}

esp_err_t audio_bridge_deinit(void)
{
    if (!audio_bridge.initialized)
    {
        return ESP_OK;
    }

    audio_bridge_stop();
    audio_bridge.initialized = false;

    ESP_LOGI(TAG, "Audio bridge deinitialized");
    return ESP_OK;
}