#ifndef AUDIO_BRIDGE_H
#define AUDIO_BRIDGE_H

#include "esp_err.h"
#include "bluetooth_hfp_handler.h"
#include "usb_audio_handler.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // Audio bridge configuration
    typedef struct
    {
        uint32_t sample_rate;          // Sample rate for audio processing
        uint8_t channels;              // Number of channels
        uint8_t bits_per_sample;       // Bits per sample
        size_t buffer_size;            // Internal processing buffer size
        bool enable_noise_reduction;   // Enable basic noise reduction
        bool enable_echo_cancellation; // Enable echo cancellation
        bool mirror_to_i2s;            // Also mirror PCM to I2S TX (for ESP32->ESP32-S3)
    } audio_bridge_config_t;

    // Audio bridge states
    typedef enum
    {
        AUDIO_BRIDGE_STATE_IDLE,
        AUDIO_BRIDGE_STATE_BT_CONNECTED,
        AUDIO_BRIDGE_STATE_USB_CONNECTED,
        AUDIO_BRIDGE_STATE_BRIDGING,
        AUDIO_BRIDGE_STATE_ERROR
    } audio_bridge_state_t;

    /**
     * @brief Initialize audio bridge
     *
     * @param config Audio bridge configuration
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t audio_bridge_init(const audio_bridge_config_t *config);

    /**
     * @brief Start audio bridging
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t audio_bridge_start(void);

    /**
     * @brief Stop audio bridging
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t audio_bridge_stop(void);

    /**
     * @brief Get current audio bridge state
     *
     * @return audio_bridge_state_t Current state
     */
    audio_bridge_state_t audio_bridge_get_state(void);

    /**
     * @brief Get audio processing statistics
     *
     * @param samples_processed Total samples processed
     * @param buffer_overruns Number of buffer overruns
     * @param buffer_underruns Number of buffer underruns
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t audio_bridge_get_stats(uint32_t *samples_processed,
                                     uint32_t *buffer_overruns,
                                     uint32_t *buffer_underruns);

    /**
     * @brief Deinitialize audio bridge
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t audio_bridge_deinit(void);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_BRIDGE_H