#include "usb_audio_handler.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/ringbuf.h"
#include "esp_tinyusb.h"
#include "tusb.h"
#include <string.h>

static const char *TAG = "USB_AUDIO_HANDLER";

// USB Audio handler state
static struct
{
    usb_audio_config_t config;
    usb_audio_state_t state;
    RingbufHandle_t audio_ringbuf;
    SemaphoreHandle_t state_mutex;
    TaskHandle_t audio_task_handle;
    bool initialized;
    bool streaming;
} usb_audio_handler = {0};

// USB Device Stack task
#define USB_DEVICE_TASK_STACK_SIZE 4096
#define USB_DEVICE_TASK_PRIORITY 5

// Audio streaming task
#define AUDIO_TASK_STACK_SIZE 4096
#define AUDIO_TASK_PRIORITY 6

// USB Audio descriptors and configuration
#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNELS 1
#define AUDIO_RESOLUTION 16

// Forward declarations
static void usb_device_task(void *pvParameters);
static void audio_streaming_task(void *pvParameters);
static void usb_audio_tx_callback(void);

// USB Audio device descriptor
static tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A, // Espressif VID
    .idProduct = 0x4001,
    .bcdDevice = 0x0100,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01};

// String descriptors
static char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04}, // 0: supported language is English (0x0409)
    "Espressif",                // 1: Manufacturer
    "ESP32-S3 Audio Bridge",    // 2: Product
    "123456",                   // 3: Serial number
    "ESP32 Audio",              // 4: Audio Interface
};

esp_err_t usb_audio_init(const usb_audio_config_t *config)
{
    if (usb_audio_handler.initialized)
    {
        ESP_LOGW(TAG, "USB audio handler already initialized");
        return ESP_OK;
    }

    if (!config)
    {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_ERR_INVALID_ARG;
    }

    // Copy configuration
    memcpy(&usb_audio_handler.config, config, sizeof(usb_audio_config_t));
    usb_audio_handler.state = USB_AUDIO_STATE_DISCONNECTED;
    usb_audio_handler.streaming = false;

    // Create mutex for thread safety
    usb_audio_handler.state_mutex = xSemaphoreCreateMutex();
    if (!usb_audio_handler.state_mutex)
    {
        ESP_LOGE(TAG, "Failed to create mutex");
        return ESP_ERR_NO_MEM;
    }

    // Create ring buffer for audio data
    usb_audio_handler.audio_ringbuf = xRingbufferCreate(config->buffer_size, RINGBUF_TYPE_BYTEBUF);
    if (!usb_audio_handler.audio_ringbuf)
    {
        ESP_LOGE(TAG, "Failed to create ring buffer");
        vSemaphoreDelete(usb_audio_handler.state_mutex);
        return ESP_ERR_NO_MEM;
    }

    // Initialize TinyUSB
    ESP_LOGI(TAG, "Initializing TinyUSB");
    const tinyusb_config_t tusb_cfg = {
        .device_descriptor = &desc_device,
        .string_descriptor = string_desc_arr,
        .string_descriptor_count = sizeof(string_desc_arr) / sizeof(string_desc_arr[0]),
        .external_phy = false,
        .configuration_descriptor = NULL, // Will be auto-generated
    };

    esp_err_t ret = tinyusb_driver_install(&tusb_cfg);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to install TinyUSB driver: %s", esp_err_to_name(ret));
        goto error;
    }

    // Create USB device task
    if (xTaskCreate(usb_device_task, "usb_device_task", USB_DEVICE_TASK_STACK_SIZE,
                    NULL, USB_DEVICE_TASK_PRIORITY, NULL) != pdTRUE)
    {
        ESP_LOGE(TAG, "Failed to create USB device task");
        ret = ESP_ERR_NO_MEM;
        goto error;
    }

    // Create audio streaming task
    if (xTaskCreate(audio_streaming_task, "audio_streaming_task", AUDIO_TASK_STACK_SIZE,
                    NULL, AUDIO_TASK_PRIORITY, &usb_audio_handler.audio_task_handle) != pdTRUE)
    {
        ESP_LOGE(TAG, "Failed to create audio streaming task");
        ret = ESP_ERR_NO_MEM;
        goto error;
    }

    usb_audio_handler.initialized = true;
    ESP_LOGI(TAG, "USB audio handler initialized successfully");
    return ESP_OK;

error:
    if (usb_audio_handler.audio_ringbuf)
    {
        vRingbufferDelete(usb_audio_handler.audio_ringbuf);
        usb_audio_handler.audio_ringbuf = NULL;
    }
    if (usb_audio_handler.state_mutex)
    {
        vSemaphoreDelete(usb_audio_handler.state_mutex);
        usb_audio_handler.state_mutex = NULL;
    }
    return ret;
}

esp_err_t usb_audio_start(void)
{
    if (!usb_audio_handler.initialized)
    {
        ESP_LOGE(TAG, "USB audio handler not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(usb_audio_handler.state_mutex, portMAX_DELAY);
    usb_audio_handler.state = USB_AUDIO_STATE_CONNECTED;
    usb_audio_handler.streaming = true;
    xSemaphoreGive(usb_audio_handler.state_mutex);

    ESP_LOGI(TAG, "USB audio started - device should appear as microphone on PC");
    return ESP_OK;
}

esp_err_t usb_audio_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (!usb_audio_handler.initialized || !usb_audio_handler.streaming)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (!data || len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    // Write to ring buffer
    BaseType_t result = xRingbufferSend(usb_audio_handler.audio_ringbuf, data, len,
                                        pdMS_TO_TICKS(timeout_ms));
    if (result != pdTRUE)
    {
        ESP_LOGW(TAG, "Ring buffer full, dropping audio data");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

esp_err_t usb_audio_stop(void)
{
    if (!usb_audio_handler.initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(usb_audio_handler.state_mutex, portMAX_DELAY);
    usb_audio_handler.streaming = false;
    usb_audio_handler.state = USB_AUDIO_STATE_CONNECTED;
    xSemaphoreGive(usb_audio_handler.state_mutex);

    ESP_LOGI(TAG, "USB audio stopped");
    return ESP_OK;
}

usb_audio_state_t usb_audio_get_state(void)
{
    if (!usb_audio_handler.initialized || !usb_audio_handler.state_mutex)
    {
        return USB_AUDIO_STATE_ERROR;
    }

    usb_audio_state_t state;
    xSemaphoreTake(usb_audio_handler.state_mutex, portMAX_DELAY);
    state = usb_audio_handler.state;
    xSemaphoreGive(usb_audio_handler.state_mutex);

    return state;
}

esp_err_t usb_audio_deinit(void)
{
    if (!usb_audio_handler.initialized)
    {
        return ESP_OK;
    }

    usb_audio_stop();

    // Delete audio task
    if (usb_audio_handler.audio_task_handle)
    {
        vTaskDelete(usb_audio_handler.audio_task_handle);
        usb_audio_handler.audio_task_handle = NULL;
    }

    // Clean up ring buffer
    if (usb_audio_handler.audio_ringbuf)
    {
        vRingbufferDelete(usb_audio_handler.audio_ringbuf);
        usb_audio_handler.audio_ringbuf = NULL;
    }

    // Clean up mutex
    if (usb_audio_handler.state_mutex)
    {
        vSemaphoreDelete(usb_audio_handler.state_mutex);
        usb_audio_handler.state_mutex = NULL;
    }

    usb_audio_handler.initialized = false;
    ESP_LOGI(TAG, "USB audio handler deinitialized");
    return ESP_OK;
}

// USB device task - handles TinyUSB
static void usb_device_task(void *pvParameters)
{
    ESP_LOGI(TAG, "USB device task started");

    while (1)
    {
        // Process TinyUSB events
        tud_task();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

// Audio streaming task - sends audio data via USB
static void audio_streaming_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Audio streaming task started");

    uint8_t *audio_data;
    size_t data_size;

    while (1)
    {
        if (usb_audio_handler.streaming && tud_audio_mounted())
        {
            // Receive audio data from ring buffer
            audio_data = (uint8_t *)xRingbufferReceive(usb_audio_handler.audio_ringbuf,
                                                       &data_size, pdMS_TO_TICKS(10));

            if (audio_data != NULL)
            {
                // Send audio data via USB
                if (tud_audio_write(audio_data, data_size))
                {
                    // Update state to streaming if successful
                    xSemaphoreTake(usb_audio_handler.state_mutex, portMAX_DELAY);
                    usb_audio_handler.state = USB_AUDIO_STATE_STREAMING;
                    xSemaphoreGive(usb_audio_handler.state_mutex);
                }

                // Return buffer space
                vRingbufferReturnItem(usb_audio_handler.audio_ringbuf, audio_data);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

// TinyUSB Audio callbacks
void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf, audio_feedback_params_t *feedback_param)
{
    // Audio feedback callback - can be used for clock synchronization
    (void)func_id;
    (void)alt_itf;
    (void)feedback_param;
}

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    // Handle audio control requests
    (void)rhport;
    (void)p_request;
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff)
{
    // Handle audio control requests
    (void)rhport;
    (void)p_request;
    (void)pBuff;
    return false;
}

bool tud_audio_tx_done_pre_load_cb(uint8_t rhport, uint8_t itf, uint8_t ep_in, uint8_t cur_alt_setting)
{
    // Called before loading new audio data for transmission
    (void)rhport;
    (void)itf;
    (void)ep_in;
    (void)cur_alt_setting;
    return true;
}

bool tud_audio_tx_done_post_load_cb(uint8_t rhport, uint16_t n_bytes_copied, uint8_t itf, uint8_t ep_in, uint8_t cur_alt_setting)
{
    // Called after loading audio data for transmission
    (void)rhport;
    (void)n_bytes_copied;
    (void)itf;
    (void)ep_in;
    (void)cur_alt_setting;
    return true;
}