#include "bluetooth_hfp_handler.h"
#include "esp_log.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_bt_main.h"
#include "esp_bt_defs.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>
#include <inttypes.h>

static const char *TAG = "BT_HFP_HANDLER";

// HFP handler state
static struct
{
    hfp_config_t config;
    hfp_state_t state;
    esp_bd_addr_t connected_device;
    esp_bd_addr_t target_device;
    SemaphoreHandle_t state_mutex;
    bool initialized;
    bool target_found;
    bool discovery_active;
    TimerHandle_t rediscovery_timer;
    TimerHandle_t slc_watchdog_timer;
    uint8_t fail_count; // 接続/探索失敗回数
    struct
    { // duplicate filter
        esp_bd_addr_t bda;
        uint32_t cod;
        uint32_t ts;
        bool audio;
    } recent[10];
    uint8_t recent_index;
    // Audio 統計
    hfp_audio_stats_t audio_stats;
    TickType_t audio_last_log_tick;
    uint64_t audio_prev_bytes;
    uint32_t audio_prev_packets;
} hfp_handler = {0};

// Forward small utility prototypes
static void start_discovery(void);
static void schedule_rediscovery(uint32_t ms);
static void rediscovery_timer_cb(TimerHandle_t t);
static bool is_duplicate_device(const esp_bd_addr_t bda, uint32_t cod, bool audio);
static void slc_watchdog_start(uint32_t ms);
static void slc_watchdog_stop(void);
static void slc_watchdog_cb(TimerHandle_t t);

// Target device name to search for
#define TARGET_DEVICE_NAME "M-5"

// Forward declarations
static void hfp_ag_callback(esp_hf_cb_event_t event, esp_hf_cb_param_t *param);
static void hfp_incoming_audio_cb(const uint8_t *buf, uint32_t len);
static uint32_t hfp_outgoing_audio_cb(uint8_t *buf, uint32_t len);
static void gap_callback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);

// Verbose helpers to decode HFP states for logging
static const char *conn_state_str(int s)
{
    switch (s)
    {
    case ESP_HF_CONNECTION_STATE_DISCONNECTED:
        return "DISCONNECTED";
    case ESP_HF_CONNECTION_STATE_CONNECTING:
        return "CONNECTING";
    case ESP_HF_CONNECTION_STATE_CONNECTED:
        return "CONNECTED";
    case ESP_HF_CONNECTION_STATE_SLC_CONNECTED:
        return "SLC_CONNECTED"; // AG will typically report CONNECTED only until SLC finishes
    case ESP_HF_CONNECTION_STATE_DISCONNECTING:
        return "DISCONNECTING";
    default:
        return "UNKNOWN";
    }
}

static const char *audio_state_str(int s)
{
    switch (s)
    {
    case ESP_HF_AUDIO_STATE_DISCONNECTED:
        return "AUDIO_DISCONNECTED";
    case ESP_HF_AUDIO_STATE_CONNECTING:
        return "AUDIO_CONNECTING";
    case ESP_HF_AUDIO_STATE_CONNECTED:
        return "AUDIO_CONNECTED_PCM";
    case ESP_HF_AUDIO_STATE_CONNECTED_MSBC:
        return "AUDIO_CONNECTED_MSBC";
    default:
        return "AUDIO_UNKNOWN";
    }
}

esp_err_t hfp_handler_init(const hfp_config_t *config)
{
    if (hfp_handler.initialized)
    {
        ESP_LOGW(TAG, "HFP handler already initialized");
        return ESP_OK;
    }

    if (!config || !config->audio_callback)
    {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_ERR_INVALID_ARG;
    }

    // Copy configuration
    memcpy(&hfp_handler.config, config, sizeof(hfp_config_t));
    hfp_handler.state = HFP_STATE_DISCONNECTED;
    hfp_handler.discovery_active = false;
    hfp_handler.recent_index = 0;
    hfp_handler.fail_count = 0;
    memset(hfp_handler.recent, 0, sizeof(hfp_handler.recent));
    memset(&hfp_handler.audio_stats, 0, sizeof(hfp_handler.audio_stats));
    hfp_handler.audio_last_log_tick = xTaskGetTickCount();
    hfp_handler.audio_prev_bytes = 0;
    hfp_handler.audio_prev_packets = 0;

    // Create mutex for thread safety
    hfp_handler.state_mutex = xSemaphoreCreateMutex();
    if (!hfp_handler.state_mutex)
    {
        ESP_LOGE(TAG, "Failed to create mutex");
        return ESP_ERR_NO_MEM;
    }

    // Release BLE memory first (if allocated) to ensure Classic BT has enough memory
    esp_err_t ret = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
    if (ret != ESP_OK)
    {
        ESP_LOGI(TAG, "BLE memory release result: %s", esp_err_to_name(ret));
    }

    // Check if BT controller is already initialized
    esp_bt_controller_status_t bt_status = esp_bt_controller_get_status();
    ESP_LOGI(TAG, "Current BT controller status: %d", bt_status);

    // Initialize Bluetooth controller with proper configuration only if not already initialized
    if (bt_status == ESP_BT_CONTROLLER_STATUS_IDLE)
    {
        esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();

        ESP_LOGI(TAG, "Attempting to initialize BT controller...");
        ret = esp_bt_controller_init(&bt_cfg);
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Failed to initialize BT controller: %s (0x%x)", esp_err_to_name(ret), ret);
            if (ret == ESP_ERR_INVALID_ARG)
            {
                ESP_LOGE(TAG, "ESP_ERR_INVALID_ARG - Check configuration parameters");
            }
            goto error;
        }
        ESP_LOGI(TAG, "BT controller initialized successfully");
    }
    else
    {
        ESP_LOGI(TAG, "BT controller already initialized, status: %d", bt_status);
    }

    // Check status again after potential initialization
    bt_status = esp_bt_controller_get_status();
    ESP_LOGI(TAG, "BT controller status after init: %d", bt_status);

    ESP_LOGI(TAG, "Attempting to enable BT controller...");
    if (bt_status != ESP_BT_CONTROLLER_STATUS_ENABLED)
    {
        ret = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Failed to enable BT controller: %s (0x%x)", esp_err_to_name(ret), ret);
            goto error;
        }
        ESP_LOGI(TAG, "BT controller enabled successfully");
    }
    else
    {
        ESP_LOGI(TAG, "BT controller already enabled");
    }

    // Initialize Bluedroid stack with configuration
    esp_bluedroid_config_t bluedroid_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ret = esp_bluedroid_init_with_cfg(&bluedroid_cfg);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to initialize Bluedroid: %s", esp_err_to_name(ret));
        goto error;
    }

    ret = esp_bluedroid_enable();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to enable Bluedroid: %s", esp_err_to_name(ret));
        goto error;
    }

    // Register GAP callback
    ret = esp_bt_gap_register_callback(gap_callback);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to register GAP callback: %s", esp_err_to_name(ret));
        goto error;
    }

    // Initialize HFP AG (Audio Gateway) to connect to headsets
    ret = esp_hf_ag_register_callback(hfp_ag_callback);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to register HFP AG callback: %s", esp_err_to_name(ret));
        goto error;
    }

    ret = esp_hf_ag_init();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to initialize HFP AG: %s", esp_err_to_name(ret));
        goto error;
    }

    // Set device name using the correct modern function
    ret = esp_bt_gap_set_device_name("ESP32-Core2-AudioBridge");
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to set device name: %s", esp_err_to_name(ret));
        goto error;
    }

    // (Optional) EIR customization skipped due to struct differences across IDF versions.

    // As AG (server), we should be connectable and discoverable for pairing
    ret = esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to set scan mode: %s", esp_err_to_name(ret));
        goto error;
    }

    // Register HCI audio data callbacks for Voice over HCI (incoming from HF headset)
    ret = esp_hf_ag_register_data_callback(hfp_incoming_audio_cb, hfp_outgoing_audio_cb);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to register HFP AG data callbacks: %s", esp_err_to_name(ret));
        goto error;
    }

    hfp_handler.rediscovery_timer = xTimerCreate("hfp_redisc", pdMS_TO_TICKS(5000), pdFALSE, NULL, rediscovery_timer_cb);
    hfp_handler.slc_watchdog_timer = xTimerCreate("hfp_slc_wd", pdMS_TO_TICKS(8000), pdFALSE, NULL, slc_watchdog_cb);
    hfp_handler.initialized = true;
    ESP_LOGI(TAG, "HFP handler initialized successfully");
    return ESP_OK;

error:
    if (hfp_handler.state_mutex)
    {
        vSemaphoreDelete(hfp_handler.state_mutex);
        hfp_handler.state_mutex = NULL;
    }
    return ret;
}

esp_err_t hfp_handler_start(void)
{
    if (!hfp_handler.initialized)
    {
        ESP_LOGE(TAG, "HFP handler not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
    hfp_handler.state = HFP_STATE_CONNECTING;
    hfp_handler.target_found = false;
    xSemaphoreGive(hfp_handler.state_mutex);

    start_discovery();

    return ESP_OK;
}

esp_err_t hfp_handler_stop(void)
{
    if (!hfp_handler.initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
    if (hfp_handler.state >= HFP_STATE_CONNECTED)
    {
        esp_hf_ag_slc_disconnect(hfp_handler.connected_device);
    }
    hfp_handler.state = HFP_STATE_DISCONNECTED;
    xSemaphoreGive(hfp_handler.state_mutex);

    ESP_LOGI(TAG, "HFP handler stopped");
    return ESP_OK;
}

hfp_state_t hfp_handler_get_state(void)
{
    if (!hfp_handler.initialized || !hfp_handler.state_mutex)
    {
        return HFP_STATE_ERROR;
    }

    hfp_state_t state;
    xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
    state = hfp_handler.state;
    xSemaphoreGive(hfp_handler.state_mutex);

    return state;
}

esp_err_t hfp_handler_deinit(void)
{
    if (!hfp_handler.initialized)
    {
        return ESP_OK;
    }

    hfp_handler_stop();

    // Deinitialize HFP AG
    esp_hf_ag_deinit();

    // Disable and deinitialize Bluetooth
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();

    if (hfp_handler.state_mutex)
    {
        vSemaphoreDelete(hfp_handler.state_mutex);
        hfp_handler.state_mutex = NULL;
    }

    hfp_handler.initialized = false;
    ESP_LOGI(TAG, "HFP handler deinitialized");
    return ESP_OK;
}

// GAP callback function
static void gap_callback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event)
    {
    case ESP_BT_GAP_DISC_RES_EVT:
    {
        uint8_t *bda = param->disc_res.bda;
        char device_name[ESP_BT_GAP_MAX_BDNAME_LEN + 1] = {0};
        bool is_audio = false;
        uint32_t cod = 0;
        for (int i = 0; i < param->disc_res.num_prop; i++)
        {
            if (param->disc_res.prop[i].type == ESP_BT_GAP_DEV_PROP_BDNAME)
            {
                memcpy(device_name, param->disc_res.prop[i].val, param->disc_res.prop[i].len);
                device_name[param->disc_res.prop[i].len] = '\0';
            }
            else if (param->disc_res.prop[i].type == ESP_BT_GAP_DEV_PROP_COD)
            {
                cod = *(uint32_t *)(param->disc_res.prop[i].val);
                uint32_t major_class = (cod >> 8) & 0x1F;
                uint32_t minor_class = (cod >> 2) & 0x3F;
                if (major_class == 0x04)
                {
                    is_audio = true;
                    ESP_LOGI(TAG, "Audio dev: " ESP_BD_ADDR_STR " CoD:0x%06lx Maj:0x%02lx Min:0x%02lx Name:%s", ESP_BD_ADDR_HEX(bda), cod, major_class, minor_class, device_name);
                }
            }
        }
        if (is_duplicate_device(bda, cod, is_audio))
        {
            if (!is_audio)
                break; // skip noisy duplicates
        }
        // Record in recent list
        hfp_handler.recent[hfp_handler.recent_index].cod = cod;
        hfp_handler.recent[hfp_handler.recent_index].audio = is_audio;
        hfp_handler.recent[hfp_handler.recent_index].ts = xTaskGetTickCount();
        memcpy(hfp_handler.recent[hfp_handler.recent_index].bda, bda, ESP_BD_ADDR_LEN);
        hfp_handler.recent_index = (hfp_handler.recent_index + 1) % (uint8_t)(sizeof(hfp_handler.recent) / sizeof(hfp_handler.recent[0]));

        if (is_audio)
        {
            xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
            if (!hfp_handler.target_found)
            {
                memcpy(hfp_handler.target_device, bda, ESP_BD_ADDR_LEN);
                hfp_handler.target_found = true;
                xSemaphoreGive(hfp_handler.state_mutex);
                ESP_LOGI(TAG, "Target (audio) selected -> stop discovery & connect");
                esp_bt_gap_cancel_discovery();
            }
            else
            {
                xSemaphoreGive(hfp_handler.state_mutex);
            }
        }
    }
    break;

    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED)
        {
            ESP_LOGI(TAG, "Discovery stopped");
            hfp_handler.discovery_active = false;
            xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
            if (hfp_handler.target_found)
            {
                ESP_LOGI(TAG, "Connecting to detected HFP device...");
                esp_err_t ret = esp_hf_ag_slc_connect(hfp_handler.target_device);
                if (ret != ESP_OK)
                {
                    ESP_LOGE(TAG, "Failed to connect (AG SLC) to device: %s", esp_err_to_name(ret));
                    hfp_handler.target_found = false;
                    if (hfp_handler.fail_count < 10)
                        hfp_handler.fail_count++;
                    uint32_t backoff = 2000u << (hfp_handler.fail_count > 4 ? 4 : hfp_handler.fail_count);
                    ESP_LOGI(TAG, "SLC connect fail fail_count=%u backoff=%u ms", hfp_handler.fail_count, (unsigned)backoff);
                    schedule_rediscovery(backoff);
                }
                else
                {
                    slc_watchdog_start(8000);
                }
            }
            else
            {
                ESP_LOGW(TAG, "No HFP device found, retrying discovery in 5 seconds...");
                hfp_handler.state = HFP_STATE_DISCONNECTED;
                if (hfp_handler.fail_count < 10)
                    hfp_handler.fail_count++;
                uint32_t backoff = 5000u + (1000u * hfp_handler.fail_count);
                ESP_LOGI(TAG, "No device fail_count=%u backoff=%u ms", hfp_handler.fail_count, (unsigned)backoff);
                schedule_rediscovery(backoff);
            }
            xSemaphoreGive(hfp_handler.state_mutex);
        }
        else if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED)
        {
            hfp_handler.discovery_active = true;
            ESP_LOGI(TAG, "Discovery started - scanning for HFP devices...");
        }
        break;

    case ESP_BT_GAP_AUTH_CMPL_EVT:
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS)
        {
            ESP_LOGI(TAG, "Authentication completed successfully");
        }
        else
        {
            ESP_LOGE(TAG, "Authentication failed, status: %d", param->auth_cmpl.stat);
        }
        break;
    case ESP_BT_GAP_PIN_REQ_EVT:
        ESP_LOGI(TAG, "PIN request, using default PIN: 0000");
        esp_bt_pin_code_t pin_code = {'0', '0', '0', '0'};
        esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin_code);
        break;
    default:
        ESP_LOGD(TAG, "GAP event: %d", event);
        break;
    }
}

// HFP client callback function
static void hfp_ag_callback(esp_hf_cb_event_t event, esp_hf_cb_param_t *param)
{
    switch (event)
    {
    case ESP_HF_CONNECTION_STATE_EVT:
        ESP_LOGI(TAG, "HFP AG connection state: %d (%s)", param->conn_stat.state, conn_state_str(param->conn_stat.state));
        xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
        if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_CONNECTED)
        {
            hfp_handler.state = HFP_STATE_CONNECTED;
            memcpy(hfp_handler.connected_device, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            ESP_LOGI(TAG, "HFP AG connected to device");
            hfp_handler.fail_count = 0; // reset on success

            // --- SLC stabilization: send basic indicator & operator responses ---
            // Typical headset expects CIND response (call=0, callsetup=0, service=1, signal=5, roam=0, battchg=5)
            esp_err_t r;
            r = esp_hf_ag_cind_response(param->conn_stat.remote_bda,
                                        /*service*/ 1,
                                        /*call*/ 0,
                                        /*callsetup*/ 0,
                                        /*callheld*/ 0,
                                        /*signal*/ 5,
                                        /*roam*/ 0,
                                        /*battchg*/ 5);
            if (r != ESP_OK)
            {
                ESP_LOGW(TAG, "CIND response failed: %s", esp_err_to_name(r));
            }
            r = esp_hf_ag_cops_response(param->conn_stat.remote_bda, "ESP32");
            if (r != ESP_OK)
            {
                ESP_LOGW(TAG, "COPS response failed: %s", esp_err_to_name(r));
            }
            // Report indicators individually as some devices rely on +CIEV stream
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_SERVICE, 1);
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_CALL, 0);
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_CALLSETUP, 0);
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_SIGNAL, 5);
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_ROAM, 0);
            esp_hf_ag_ciev_report(param->conn_stat.remote_bda, ESP_HF_IND_TYPE_BATTCHG, 5);

            // Schedule automatic SCO (audio) connection after a short delay to allow SLC AT exchange to settle
            esp_bd_addr_t remote_copy;
            memcpy(remote_copy, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            // FreeRTOS (C) ではラムダ不可。専用タスク関数を使用。
            extern void hfp_auto_audio_task(void *ctx); // forward declare (add below)
            xTaskCreate(hfp_auto_audio_task, "hfp_auto_audio", 3072, remote_copy, 5, NULL);
        }
        else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED)
        {
            hfp_handler.state = HFP_STATE_DISCONNECTED;
            memset(hfp_handler.connected_device, 0, ESP_BD_ADDR_LEN);
            ESP_LOGI(TAG, "HFP AG disconnected from device");
            slc_watchdog_stop();
            if (hfp_handler.fail_count < 10)
                hfp_handler.fail_count++;
            uint32_t backoff = 2000u << (hfp_handler.fail_count > 4 ? 4 : hfp_handler.fail_count);
            ESP_LOGI(TAG, "Disconnected fail_count=%u scheduling rediscovery in %u ms", hfp_handler.fail_count, (unsigned)backoff);
            schedule_rediscovery(backoff);
        }
        xSemaphoreGive(hfp_handler.state_mutex);
        break;

    case ESP_HF_AUDIO_STATE_EVT:
        ESP_LOGI(TAG, "HFP AG audio state: %d (%s)", param->audio_stat.state, audio_state_str(param->audio_stat.state));
        xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
        if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED ||
            param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC)
        {
            hfp_handler.state = HFP_STATE_AUDIO_CONNECTED;
            ESP_LOGI(TAG, "HFP AG audio connected - ready to receive microphone data");
            hfp_handler.fail_count = 0; // full success
            hfp_handler.audio_stats.wideband = false;
            hfp_handler.audio_last_log_tick = xTaskGetTickCount();
            memset(&hfp_handler.audio_stats, 0, sizeof(hfp_handler.audio_stats));
            hfp_handler.audio_prev_bytes = 0;
            hfp_handler.audio_prev_packets = 0;
        }
        else
        {
            if (hfp_handler.state == HFP_STATE_AUDIO_CONNECTED)
            {
                hfp_handler.state = HFP_STATE_CONNECTED;
            }
        }
        xSemaphoreGive(hfp_handler.state_mutex);
        if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED || param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC)
        {
            slc_watchdog_stop();
        }
        if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC)
        {
            xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
            hfp_handler.audio_stats.wideband = true;
            xSemaphoreGive(hfp_handler.state_mutex);
            ESP_LOGI(TAG, "Detected wideband (mSBC) audio session");
        }
        break;

    default:
        break;
    }
}

// Incoming SCO audio from HF headset over HCI
static void hfp_incoming_audio_cb(const uint8_t *buf, uint32_t len)
{
    if (!buf || len == 0)
        return;
    // 統計更新
    if (hfp_handler.state_mutex)
    {
        xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
        hfp_handler.audio_stats.bytes += len;
        hfp_handler.audio_stats.packets++;
        TickType_t now = xTaskGetTickCount();
        if ((now - hfp_handler.audio_last_log_tick) > pdMS_TO_TICKS(10000))
        {
            TickType_t diff = now - hfp_handler.audio_last_log_tick;
            uint32_t elapsed_ms = diff * portTICK_PERIOD_MS;
            if (elapsed_ms > 0)
            {
                uint64_t cur_bytes = hfp_handler.audio_stats.bytes;
                uint32_t cur_pkts = hfp_handler.audio_stats.packets;
                uint64_t delta_bytes = (cur_bytes >= hfp_handler.audio_prev_bytes) ? (cur_bytes - hfp_handler.audio_prev_bytes) : 0;
                uint32_t bps = (uint32_t)((delta_bytes * 1000ULL) / elapsed_ms);
                hfp_handler.audio_stats.last_rate_bps = bps;
                hfp_handler.audio_stats.last_pcm_hz = bps / 2; // 16-bit mono仮定
                ESP_LOGI(TAG, "AUDIO STATS: bytes=%llu packets=%" PRIu32 " (+%" PRIu32 ") rate=%" PRIu32 " B/s (~%" PRIu32 " Hz) wideband=%s",
                         (unsigned long long)cur_bytes,
                         hfp_handler.audio_stats.packets,
                         (cur_pkts >= hfp_handler.audio_prev_packets) ? (cur_pkts - hfp_handler.audio_prev_packets) : 0,
                         bps,
                         hfp_handler.audio_stats.last_pcm_hz,
                         hfp_handler.audio_stats.wideband ? "YES" : "NO");
                // 先頭パケット付近で簡易パターン判定（mSBCヘッダ目視支援）: 最初の数バイトダンプ（最初のログ時のみ）
                static bool dumped = false;
                if (!dumped)
                {
                    int dump_len = len < 24 ? (int)len : 24;
                    char hex[24 * 3 + 1];
                    for (int i = 0; i < dump_len; ++i)
                        sprintf(&hex[i * 3], "%02X ", buf[i]);
                    hex[dump_len * 3] = '\0';
                    ESP_LOGI(TAG, "First frame snippet: %s", hex);
                    dumped = true;
                }
            }
            hfp_handler.audio_last_log_tick = now;
            hfp_handler.audio_prev_bytes = hfp_handler.audio_stats.bytes;
            hfp_handler.audio_prev_packets = hfp_handler.audio_stats.packets;
        }
        xSemaphoreGive(hfp_handler.state_mutex);
    }
    if (hfp_handler.config.audio_callback)
    {
        // Pass through to USB/audio pipeline
        hfp_handler.config.audio_callback((uint8_t *)buf, (size_t)len);
    }
}

// Outgoing SCO audio to HF headset over HCI (if we need to send audio)
static uint32_t hfp_outgoing_audio_cb(uint8_t *buf, uint32_t len)
{
    // For now we don't send uplink audio; return 0 indicates no data
    (void)buf;
    (void)len;
    return 0;
}

// Task to delay and then attempt SCO (audio) connection
void hfp_auto_audio_task(void *ctx)
{
    esp_bd_addr_t bda;
    memcpy(bda, ctx, ESP_BD_ADDR_LEN);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_err_t ar = esp_hf_ag_audio_connect(bda);
    if (ar != ESP_OK)
    {
        ESP_LOGW(TAG, "Auto audio connect failed: %s", esp_err_to_name(ar));
    }
    else
    {
        ESP_LOGI(TAG, "Auto audio connect requested");
    }
    vTaskDelete(NULL);
}

// ================= Utility / timers =================
static void start_discovery(void)
{
    if (!hfp_handler.initialized)
        return;
    if (hfp_handler.discovery_active)
    {
        ESP_LOGD(TAG, "Discovery already active");
        return;
    }
    esp_err_t ret = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 10, 0);
    if (ret == ESP_OK)
    {
        hfp_handler.discovery_active = true;
        ESP_LOGI(TAG, "Discovery started (10 * 1.28s)");
    }
    else
    {
        ESP_LOGE(TAG, "Failed to start discovery: %s", esp_err_to_name(ret));
    }
}

static void schedule_rediscovery(uint32_t ms)
{
    if (!hfp_handler.rediscovery_timer)
        return;
    xTimerStop(hfp_handler.rediscovery_timer, 0);
    xTimerChangePeriod(hfp_handler.rediscovery_timer, pdMS_TO_TICKS(ms), 0);
    xTimerStart(hfp_handler.rediscovery_timer, 0);
    ESP_LOGI(TAG, "Scheduled rediscovery in %u ms", (unsigned)ms);
}

static void rediscovery_timer_cb(TimerHandle_t t)
{
    (void)t;
    if (hfp_handler.state == HFP_STATE_DISCONNECTED || hfp_handler.state == HFP_STATE_CONNECTING)
    {
        if (hfp_handler.target_found)
        {
            ESP_LOGI(TAG, "Rediscovery timer fired -> direct SLC reconnect attempt (fail_count=%u)", hfp_handler.fail_count);
            esp_err_t r = esp_hf_ag_slc_connect(hfp_handler.target_device);
            if (r != ESP_OK)
            {
                ESP_LOGW(TAG, "Direct reconnect failed: %s", esp_err_to_name(r));
                hfp_handler.target_found = false; // fallback to new discovery next
                if (hfp_handler.fail_count < 10)
                    hfp_handler.fail_count++;
                uint32_t backoff = 2000u << (hfp_handler.fail_count > 4 ? 4 : hfp_handler.fail_count); // 2s..32s
                schedule_rediscovery(backoff);
            }
            else
            {
                slc_watchdog_start(8000);
            }
        }
        else
        {
            ESP_LOGI(TAG, "Rediscovery timer fired -> start discovery (fail_count=%u)", hfp_handler.fail_count);
            start_discovery();
        }
    }
}

static bool is_duplicate_device(const esp_bd_addr_t bda, uint32_t cod, bool audio)
{
    for (size_t i = 0; i < sizeof(hfp_handler.recent) / sizeof(hfp_handler.recent[0]); i++)
    {
        if (memcmp(hfp_handler.recent[i].bda, bda, ESP_BD_ADDR_LEN) == 0 && hfp_handler.recent[i].cod == cod)
        {
            // If previous record was audio, allow sparse repeats; here we simply classify as duplicate
            return true;
        }
    }
    return false;
}

static void slc_watchdog_start(uint32_t ms)
{
    if (!hfp_handler.slc_watchdog_timer)
        return;
    xTimerStop(hfp_handler.slc_watchdog_timer, 0);
    xTimerChangePeriod(hfp_handler.slc_watchdog_timer, pdMS_TO_TICKS(ms), 0);
    xTimerStart(hfp_handler.slc_watchdog_timer, 0);
    ESP_LOGI(TAG, "SLC watchdog started (%ums)", (unsigned)ms);
}

static void slc_watchdog_stop(void)
{
    if (!hfp_handler.slc_watchdog_timer)
        return;
    xTimerStop(hfp_handler.slc_watchdog_timer, 0);
}

static void slc_watchdog_cb(TimerHandle_t t)
{
    (void)t;
    // If still not audio-connected, reset and rediscover
    if (hfp_handler.state == HFP_STATE_CONNECTED)
    {
        ESP_LOGW(TAG, "SLC watchdog timeout -> restarting discovery");
        hfp_handler.target_found = false;
        schedule_rediscovery(1000);
    }
}

esp_err_t hfp_handler_get_audio_stats(hfp_audio_stats_t *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    if (!hfp_handler.initialized || !hfp_handler.state_mutex)
        return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(hfp_handler.state_mutex, portMAX_DELAY);
    *out = hfp_handler.audio_stats; // 構造体コピー
    xSemaphoreGive(hfp_handler.state_mutex);
    return ESP_OK;
}
bool hfp_handler_is_discovering(void)
{
    return hfp_handler.discovery_active;
}