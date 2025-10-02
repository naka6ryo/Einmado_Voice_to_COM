#include "audio_bridge.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include <string.h>
#include <math.h>
#include <inttypes.h>
#include "i2s_output.h"

static const char *TAG = "AUDIO_BRIDGE";

// Audio bridge handler state
static struct
{
    audio_bridge_config_t config;
    audio_bridge_state_t state;
    hfp_config_t hfp_config;
    usb_audio_config_t usb_config;
    SemaphoreHandle_t state_mutex;
    TaskHandle_t processing_task_handle;
    QueueHandle_t audio_queue;
    bool initialized;
    bool running;

    // Statistics
    uint32_t samples_processed;
    uint32_t buffer_overruns;
    uint32_t buffer_underruns;
} audio_bridge = {0};

// Audio processing constants
#define AUDIO_QUEUE_SIZE 10
#define AUDIO_PROCESSING_TASK_STACK_SIZE 8192
#define AUDIO_PROCESSING_TASK_PRIORITY 7
#define AUDIO_FRAME_SIZE 320 // 20ms at 16kHz mono
#define MAX_AUDIO_FRAME_SIZE 1024

// Audio frame structure
typedef struct
{
    uint8_t data[MAX_AUDIO_FRAME_SIZE];
    size_t length;
    uint32_t timestamp;
} audio_frame_t;

// Forward declarations
static void audio_processing_task(void *pvParameters);
static void bluetooth_audio_callback(uint8_t *data, size_t len);
static esp_err_t process_audio_frame(uint8_t *input_data, size_t input_len,
                                     uint8_t *output_data, size_t *output_len);
static void apply_noise_reduction(int16_t *samples, size_t sample_count);
static void apply_gain_control(int16_t *samples, size_t sample_count);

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
    audio_bridge.state = AUDIO_BRIDGE_STATE_IDLE;
    audio_bridge.running = false;

    // Initialize statistics
    audio_bridge.samples_processed = 0;
    audio_bridge.buffer_overruns = 0;
    audio_bridge.buffer_underruns = 0;

    // Create mutex for thread safety
    audio_bridge.state_mutex = xSemaphoreCreateMutex();
    if (!audio_bridge.state_mutex)
    {
        ESP_LOGE(TAG, "Failed to create mutex");
        return ESP_ERR_NO_MEM;
    }

    // Create audio processing queue
    audio_bridge.audio_queue = xQueueCreate(AUDIO_QUEUE_SIZE, sizeof(audio_frame_t));
    if (!audio_bridge.audio_queue)
    {
        ESP_LOGE(TAG, "Failed to create audio queue");
        vSemaphoreDelete(audio_bridge.state_mutex);
        return ESP_ERR_NO_MEM;
    }

    // Configure HFP handler
    audio_bridge.hfp_config.audio_callback = bluetooth_audio_callback;
    audio_bridge.hfp_config.sample_rate = config->sample_rate;
    audio_bridge.hfp_config.channels = config->channels;
    audio_bridge.hfp_config.bits_per_sample = config->bits_per_sample;

    // Initialize HFP handler
    esp_err_t ret = hfp_handler_init(&audio_bridge.hfp_config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to initialize HFP handler: %s", esp_err_to_name(ret));
        goto error;
    }

    // Configure USB audio handler
    audio_bridge.usb_config.sample_rate = config->sample_rate;
    audio_bridge.usb_config.channels = config->channels;
    audio_bridge.usb_config.bits_per_sample = config->bits_per_sample;
    audio_bridge.usb_config.buffer_size = config->buffer_size;

    // Initialize USB audio handler
    ret = usb_audio_init(&audio_bridge.usb_config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to initialize USB audio handler: %s", esp_err_to_name(ret));
        goto error;
    }

    // Optional: Initialize I2S mirror (for ESP32->ESP32-S3 デュアルチップ)
    if (config->mirror_to_i2s)
    {
        i2s_output_config_t i2s_cfg = {
            .sample_rate = config->sample_rate,
            .bits_per_sample = config->bits_per_sample,
            .channels = config->channels,
            // ピンは環境に合わせて調整（仮のGPIO番号）。未配線なら -1 にしてください。
            .bck_io_num = 26,
            .ws_io_num = 25,
            .data_out_num = 22,
        };
        esp_err_t ir = i2s_output_init(&i2s_cfg);
        if (ir != ESP_OK)
        {
            ESP_LOGW(TAG, "I2S output init failed: %s", esp_err_to_name(ir));
        }
        else
        {
            ESP_LOGI(TAG, "I2S mirror enabled (BCK=26, WS=25, DOUT=22)");
        }
    }

    // Create audio processing task
    if (xTaskCreate(audio_processing_task, "audio_processing",
                    AUDIO_PROCESSING_TASK_STACK_SIZE, NULL,
                    AUDIO_PROCESSING_TASK_PRIORITY,
                    &audio_bridge.processing_task_handle) != pdTRUE)
    {
        ESP_LOGE(TAG, "Failed to create audio processing task");
        ret = ESP_ERR_NO_MEM;
        goto error;
    }

    audio_bridge.initialized = true;
    ESP_LOGI(TAG, "Audio bridge initialized successfully");
    ESP_LOGI(TAG, "Sample rate: %" PRIu32 " Hz, Channels: %d, Bits: %" PRIu32,
             config->sample_rate, config->channels, (uint32_t)config->bits_per_sample);

    if (config->enable_noise_reduction)
    {
        ESP_LOGI(TAG, "Noise reduction enabled");
    }
    if (config->enable_echo_cancellation)
    {
        ESP_LOGI(TAG, "Echo cancellation enabled");
    }

    return ESP_OK;

error:
    if (audio_bridge.audio_queue)
    {
        vQueueDelete(audio_bridge.audio_queue);
        audio_bridge.audio_queue = NULL;
    }
    if (audio_bridge.state_mutex)
    {
        vSemaphoreDelete(audio_bridge.state_mutex);
        audio_bridge.state_mutex = NULL;
    }
    return ret;
}

esp_err_t audio_bridge_start(void)
{
    if (!audio_bridge.initialized)
    {
        ESP_LOGE(TAG, "Audio bridge not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
    audio_bridge.running = true;
    xSemaphoreGive(audio_bridge.state_mutex);

    // Start USB audio first
    esp_err_t ret = usb_audio_start();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to start USB audio: %s", esp_err_to_name(ret));
        return ret;
    }

    xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
    audio_bridge.state = AUDIO_BRIDGE_STATE_USB_CONNECTED;
    xSemaphoreGive(audio_bridge.state_mutex);

    // Start HFP handler
    ret = hfp_handler_start();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to start HFP handler: %s", esp_err_to_name(ret));
        usb_audio_stop();
        return ret;
    }

    ESP_LOGI(TAG, "Audio bridge started - ready for Bluetooth connection");
    ESP_LOGI(TAG, "Please pair your Bluetooth headset with microphone");

    return ESP_OK;
}

esp_err_t audio_bridge_stop(void)
{
    if (!audio_bridge.initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
    audio_bridge.running = false;
    audio_bridge.state = AUDIO_BRIDGE_STATE_IDLE;
    xSemaphoreGive(audio_bridge.state_mutex);

    // Stop handlers
    hfp_handler_stop();
    usb_audio_stop();

    // Clear audio queue
    audio_frame_t frame;
    while (xQueueReceive(audio_bridge.audio_queue, &frame, 0) == pdTRUE)
    {
        // Just consume remaining frames
    }

    ESP_LOGI(TAG, "Audio bridge stopped");
    return ESP_OK;
}

audio_bridge_state_t audio_bridge_get_state(void)
{
    if (!audio_bridge.initialized || !audio_bridge.state_mutex)
    {
        return AUDIO_BRIDGE_STATE_ERROR;
    }

    audio_bridge_state_t state;
    xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
    state = audio_bridge.state;
    xSemaphoreGive(audio_bridge.state_mutex);

    return state;
}

esp_err_t audio_bridge_get_stats(uint32_t *samples_processed,
                                 uint32_t *buffer_overruns,
                                 uint32_t *buffer_underruns)
{
    if (!audio_bridge.initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (samples_processed)
        *samples_processed = audio_bridge.samples_processed;
    if (buffer_overruns)
        *buffer_overruns = audio_bridge.buffer_overruns;
    if (buffer_underruns)
        *buffer_underruns = audio_bridge.buffer_underruns;

    return ESP_OK;
}

esp_err_t audio_bridge_deinit(void)
{
    if (!audio_bridge.initialized)
    {
        return ESP_OK;
    }

    audio_bridge_stop();

    // Stop and delete processing task
    if (audio_bridge.processing_task_handle)
    {
        vTaskDelete(audio_bridge.processing_task_handle);
        audio_bridge.processing_task_handle = NULL;
    }

    // Deinitialize handlers
    hfp_handler_deinit();
    usb_audio_deinit();
    if (audio_bridge.config.mirror_to_i2s)
    {
        i2s_output_deinit();
    }

    // Clean up queue
    if (audio_bridge.audio_queue)
    {
        vQueueDelete(audio_bridge.audio_queue);
        audio_bridge.audio_queue = NULL;
    }

    // Clean up mutex
    if (audio_bridge.state_mutex)
    {
        vSemaphoreDelete(audio_bridge.state_mutex);
        audio_bridge.state_mutex = NULL;
    }

    audio_bridge.initialized = false;
    ESP_LOGI(TAG, "Audio bridge deinitialized");
    return ESP_OK;
}

// Bluetooth audio callback - called when audio data is received from headset
static void bluetooth_audio_callback(uint8_t *data, size_t len)
{
    if (!audio_bridge.running || !data || len == 0)
    {
        return;
    }

    // Update connection state if not already set
    xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
    if (audio_bridge.state == AUDIO_BRIDGE_STATE_USB_CONNECTED)
    {
        audio_bridge.state = AUDIO_BRIDGE_STATE_BT_CONNECTED;
    }
    xSemaphoreGive(audio_bridge.state_mutex);

    // Create audio frame
    audio_frame_t frame;
    frame.length = (len > MAX_AUDIO_FRAME_SIZE) ? MAX_AUDIO_FRAME_SIZE : len;
    memcpy(frame.data, data, frame.length);
    frame.timestamp = esp_timer_get_time() / 1000; // Convert to milliseconds

    // Send to processing queue
    if (xQueueSend(audio_bridge.audio_queue, &frame, 0) != pdTRUE)
    {
        audio_bridge.buffer_overruns++;
        ESP_LOGW(TAG, "Audio queue full, dropping frame");
    }
}

// Audio processing task
static void audio_processing_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Audio processing task started");

    audio_frame_t input_frame;
    uint8_t processed_data[MAX_AUDIO_FRAME_SIZE];
    size_t processed_len;

    while (1)
    {
        // Wait for audio frame
        if (xQueueReceive(audio_bridge.audio_queue, &input_frame, pdMS_TO_TICKS(100)) == pdTRUE)
        {

            if (!audio_bridge.running)
            {
                continue;
            }

            // Process audio frame
            esp_err_t ret = process_audio_frame(input_frame.data, input_frame.length,
                                                processed_data, &processed_len);

            if (ret == ESP_OK && processed_len > 0)
            {
                // Update state to bridging
                xSemaphoreTake(audio_bridge.state_mutex, portMAX_DELAY);
                if (audio_bridge.state == AUDIO_BRIDGE_STATE_BT_CONNECTED)
                {
                    audio_bridge.state = AUDIO_BRIDGE_STATE_BRIDGING;
                }
                xSemaphoreGive(audio_bridge.state_mutex);

                // Send processed audio to USB
                ret = usb_audio_write(processed_data, processed_len, 10);
                if (ret != ESP_OK)
                {
                    audio_bridge.buffer_underruns++;
                }

                // Mirror PCM to I2S if enabled
                if (audio_bridge.config.mirror_to_i2s)
                {
                    (void)i2s_output_write(processed_data, processed_len, 10);
                }

                // Update statistics
                audio_bridge.samples_processed += processed_len / (audio_bridge.config.bits_per_sample / 8);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

// Audio processing function
static esp_err_t process_audio_frame(uint8_t *input_data, size_t input_len,
                                     uint8_t *output_data, size_t *output_len)
{
    if (!input_data || !output_data || !output_len || input_len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    // Copy input to output first
    memcpy(output_data, input_data, input_len);
    *output_len = input_len;

    // Convert to 16-bit samples for processing
    int16_t *samples = (int16_t *)output_data;
    size_t sample_count = input_len / sizeof(int16_t);

    // Apply audio processing
    if (audio_bridge.config.enable_noise_reduction)
    {
        apply_noise_reduction(samples, sample_count);
    }

    // Apply gain control
    apply_gain_control(samples, sample_count);

    return ESP_OK;
}

// Simple noise reduction (basic high-pass filter)
static void apply_noise_reduction(int16_t *samples, size_t sample_count)
{
    static int16_t prev_sample = 0;
    static int16_t prev_output = 0;

    // Simple high-pass filter to remove low-frequency noise
    const float alpha = 0.95f; // Filter coefficient

    for (size_t i = 0; i < sample_count; i++)
    {
        int16_t current_sample = samples[i];
        int16_t output = (int16_t)(alpha * (prev_output + current_sample - prev_sample));

        samples[i] = output;
        prev_sample = current_sample;
        prev_output = output;
    }
}

// Automatic gain control
static void apply_gain_control(int16_t *samples, size_t sample_count)
{
    static float current_gain = 1.0f;
    const float target_rms = 8192.0f; // Target RMS level
    const float adaptation_rate = 0.001f;

    // Calculate RMS of current frame
    float rms = 0.0f;
    for (size_t i = 0; i < sample_count; i++)
    {
        float sample = (float)samples[i];
        rms += sample * sample;
    }
    rms = sqrtf(rms / sample_count);

    // Adapt gain
    if (rms > 0.0f)
    {
        float desired_gain = target_rms / rms;
        current_gain += adaptation_rate * (desired_gain - current_gain);

        // Limit gain to reasonable range
        if (current_gain > 4.0f)
            current_gain = 4.0f;
        if (current_gain < 0.1f)
            current_gain = 0.1f;

        // Apply gain
        for (size_t i = 0; i < sample_count; i++)
        {
            float processed_sample = (float)samples[i] * current_gain;

            // Clip to prevent overflow
            if (processed_sample > 32767.0f)
                processed_sample = 32767.0f;
            if (processed_sample < -32768.0f)
                processed_sample = -32768.0f;

            samples[i] = (int16_t)processed_sample;
        }
    }
}