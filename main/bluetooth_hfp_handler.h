#ifndef BLUETOOTH_HFP_HANDLER_H
#define BLUETOOTH_HFP_HANDLER_H

#include "esp_err.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_hf_ag_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // Audio callback function type for received microphone data
    typedef void (*hfp_audio_callback_t)(uint8_t *data, size_t len);

    // Configuration structure for HFP handler
    typedef struct
    {
        hfp_audio_callback_t audio_callback;
        uint32_t sample_rate;
        uint8_t channels;
        uint8_t bits_per_sample;
    } hfp_config_t;

    // Audio 統計情報
    typedef struct
    {
        uint64_t bytes;         // 受信総バイト数
        uint32_t packets;       // コールバック呼び出し回数
        uint32_t drops;         // ドロップ（コールバック未呼出やバッファ満杯等で破棄予定箇所があれば増加）
        uint32_t last_rate_bps; // 直近計測した1秒換算B/s
        uint32_t last_pcm_hz;   // 上記から推定したサンプルレート (bytes/2)
        bool wideband;          // AUDIO_CONNECTED_MSBC を検知したら true
    } hfp_audio_stats_t;

    // HFP connection states
    typedef enum
    {
        HFP_STATE_DISCONNECTED,
        HFP_STATE_CONNECTING,
        HFP_STATE_CONNECTED,
        HFP_STATE_AUDIO_CONNECTED,
        HFP_STATE_ERROR
    } hfp_state_t;

    /**
     * @brief Initialize Bluetooth HFP handler
     *
     * @param config Configuration for HFP handler
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t hfp_handler_init(const hfp_config_t *config);

    /**
     * @brief Start Bluetooth discovery and connection
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t hfp_handler_start(void);

    /**
     * @brief Stop HFP handler and disconnect
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t hfp_handler_stop(void);

    /**
     * @brief Get current HFP connection state
     *
     * @return hfp_state_t Current state
     */
    hfp_state_t hfp_handler_get_state(void);

    /**
     * @brief 現在デバイス探索（ペアリング待ち）中かどうか
     */
    bool hfp_handler_is_discovering(void);

    /**
     * @brief 直近の音声統計を取得（コピー）
     * @param out 取得先ポインタ（NULL不可）
     * @return ESP_OK / ESP_ERR_INVALID_STATE
     */
    esp_err_t hfp_handler_get_audio_stats(hfp_audio_stats_t *out);

    /**
     * @brief Deinitialize HFP handler
     *
     * @return esp_err_t ESP_OK on success
     */
    esp_err_t hfp_handler_deinit(void);

#ifdef __cplusplus
}
#endif

#endif // BLUETOOTH_HFP_HANDLER_H