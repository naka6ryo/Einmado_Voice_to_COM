#ifndef USB_AUDIO_HANDLER_H
#define USB_AUDIO_HANDLER_H

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // USB Audio configuration
    typedef struct
    {
        uint32_t sample_rate;    // Sample rate (8000, 16000, 44100, 48000)
        uint8_t channels;        // Number of channels (1 or 2)
        uint8_t bits_per_sample; // Bits per sample (16 or 24)
        size_t buffer_size;      // Internal buffer size
    } usb_audio_config_t;

    // USB Audio states
    typedef enum
    {
        USB_AUDIO_STATE_DISCONNECTED,
        USB_AUDIO_STATE_CONNECTED,
        USB_AUDIO_STATE_STREAMING,
        USB_AUDIO_STATE_ERROR
    } usb_audio_state_t;

    /**
     * @brief Initialize USB Audio Class device
     *
     * @param config USB audio configuration
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t usb_audio_init(const usb_audio_config_t *config);

    /**
     * @brief Start USB audio streaming
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t usb_audio_start(void);

    /**
     * @brief Write audio data to USB stream
     *
     * @param data Audio data buffer
     * @param len Length of audio data
     * @param timeout_ms Timeout in milliseconds
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t usb_audio_write(const uint8_t *data, size_t len, uint32_t timeout_ms);

    /**
     * @brief Stop USB audio streaming
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t usb_audio_stop(void);

    /**
     * @brief Get current USB audio state
     *
     * @return usb_audio_state_t Current state
     */
    usb_audio_state_t usb_audio_get_state(void);

    /**
     * @brief Deinitialize USB audio handler
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t usb_audio_deinit(void);

#ifdef __cplusplus
}
#endif

#endif // USB_AUDIO_HANDLER_H