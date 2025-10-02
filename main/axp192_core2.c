#include "axp192_core2.h"
#include "driver/i2c.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// References: M5Stack Core2 AXP192 sequences
// - SetLDOVoltage(2, 3300) -> regs 0x28[7:4]
// - SetLDOEnable(2, true)  -> reg 0x12 bit2
// - SetDCVoltage(2, 2800~3300) -> reg 0x27
// - SetDCDC3(true) -> reg 0x12 bit1
// - SetLCDRSet toggle -> reg 0x96 bit1

static const char *TAG = "CORE2_PMU";

#define CORE2_I2C_PORT I2C_NUM_0
#define CORE2_I2C_SDA 21
#define CORE2_I2C_SCL 22
#define AXP192_ADDR 0x34

static esp_err_t axp_write(uint8_t reg, uint8_t data)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (AXP192_ADDR << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, reg, true);
    i2c_master_write_byte(cmd, data, true);
    i2c_master_stop(cmd);
    esp_err_t ret = i2c_master_cmd_begin(CORE2_I2C_PORT, cmd, pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    return ret;
}

static esp_err_t axp_read(uint8_t reg, uint8_t *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (AXP192_ADDR << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, reg, true);
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (AXP192_ADDR << 1) | I2C_MASTER_READ, true);
    i2c_master_read_byte(cmd, out, I2C_MASTER_NACK);
    i2c_master_stop(cmd);
    esp_err_t ret = i2c_master_cmd_begin(CORE2_I2C_PORT, cmd, pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    return ret;
}

static esp_err_t axp_update_bits(uint8_t reg, uint8_t mask, bool set)
{
    uint8_t val = 0;
    ESP_RETURN_ON_ERROR(axp_read(reg, &val), TAG, "read 0x%02x", reg);
    uint8_t newv = set ? (val | mask) : (val & ~mask);
    if (newv == val)
        return ESP_OK;
    return axp_write(reg, newv);
}

esp_err_t core2_pmu_enable_lcd(void)
{
    static bool done = false;
    if (done)
        return ESP_OK;

    // Init I2C if not already (match Arduino timing)
    static bool i2c_inited = false;
    if (!i2c_inited)
    {
        i2c_config_t conf = {
            .mode = I2C_MODE_MASTER,
            .sda_io_num = CORE2_I2C_SDA,
            .scl_io_num = CORE2_I2C_SCL,
            .sda_pullup_en = GPIO_PULLUP_ENABLE,
            .scl_pullup_en = GPIO_PULLUP_ENABLE,
            .master.clk_speed = 400000,
            .clk_flags = 0,
        };
        ESP_RETURN_ON_ERROR(i2c_param_config(CORE2_I2C_PORT, &conf), TAG, "i2c cfg");
        ESP_RETURN_ON_ERROR(i2c_driver_install(CORE2_I2C_PORT, conf.mode, 0, 0, 0), TAG, "i2c install");
        i2c_inited = true;
        ESP_LOGI(TAG, "I2C initialized on SDA=%d, SCL=%d", CORE2_I2C_SDA, CORE2_I2C_SCL);
        vTaskDelay(pdMS_TO_TICKS(50)); // Let I2C settle
    }

    // Follow exact M5Core2 Arduino begin() sequence
    ESP_LOGI(TAG, "Starting AXP192 initialization...");

    // AXP192 30H - VBUS limit off
    ESP_RETURN_ON_ERROR(axp_update_bits(0x30, 0x04, false), TAG, "keep existing 30H[2]");
    ESP_RETURN_ON_ERROR(axp_update_bits(0x30, 0x02, true), TAG, "VBUS limit off");
    ESP_LOGI(TAG, "VBUS limit disabled");

    // AXP192 GPIO1:OD OUTPUT
    ESP_RETURN_ON_ERROR(axp_update_bits(0x92, 0xF8, false), TAG, "GPIO1 OD output");
    ESP_LOGI(TAG, "GPIO1 configured");

    // AXP192 GPIO2:OD OUTPUT
    ESP_RETURN_ON_ERROR(axp_update_bits(0x93, 0xF8, false), TAG, "GPIO2 OD output");
    ESP_LOGI(TAG, "GPIO2 configured");

    // AXP192 RTC CHG - enable RTC battery charging
    uint8_t reg35 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x35, &reg35), TAG, "rd 0x35");
    reg35 = (reg35 & 0x1C) | 0xA2;
    ESP_RETURN_ON_ERROR(axp_write(0x35, reg35), TAG, "wr 0x35 RTC CHG");
    ESP_LOGI(TAG, "RTC battery charging enabled");

    // SetESPVoltage(3350) - DCDC1
    uint8_t v_esp = (uint8_t)(((3350 - 700) / 25) & 0x7F);
    uint8_t reg26 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x26, &reg26), TAG, "rd 0x26");
    reg26 = (reg26 & 0x80) | v_esp;
    ESP_RETURN_ON_ERROR(axp_write(0x26, reg26), TAG, "wr 0x26 ESP voltage");
    ESP_LOGI(TAG, "ESP32 voltage set to 3.35V");

    // SetLcdVoltage(2800) - DCDC3
    uint8_t v_lcd = (uint8_t)(((2800 - 700) / 25) & 0x7F);
    uint8_t reg27 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x27, &reg27), TAG, "rd 0x27");
    reg27 = (reg27 & 0x80) | v_lcd;
    ESP_RETURN_ON_ERROR(axp_write(0x27, reg27), TAG, "wr 0x27 LCD voltage");
    ESP_LOGI(TAG, "LCD backlight voltage set to 2.8V");

    // SetLDOVoltage(2, 3300) - LCD logic and SD card
    uint8_t reg28 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x28, &reg28), TAG, "rd 0x28");
    reg28 = (reg28 & 0x0F) | (0x0F << 4); // 3.3V
    ESP_RETURN_ON_ERROR(axp_write(0x28, reg28), TAG, "wr 0x28 LDO2");
    ESP_LOGI(TAG, "LDO2 voltage set to 3.3V");

    // SetLDOVoltage(3, 2000) - Vibrator
    reg28 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x28, &reg28), TAG, "rd 0x28 again");
    reg28 = (reg28 & 0xF0) | 0x02; // 2.0V
    ESP_RETURN_ON_ERROR(axp_write(0x28, reg28), TAG, "wr 0x28 LDO3");
    ESP_LOGI(TAG, "LDO3 voltage set to 2.0V");

    // Enable power outputs: LDO2, DCDC3, EXTEN (some Core2 variants require EXTEN for LCD/backlight)
    ESP_RETURN_ON_ERROR(axp_update_bits(0x12, 1 << 2, true), TAG, "LDO2 enable");
    ESP_RETURN_ON_ERROR(axp_update_bits(0x12, 1 << 1, true), TAG, "DCDC3 enable");
    ESP_RETURN_ON_ERROR(axp_update_bits(0x12, 1 << 6, true), TAG, "EXTEN enable");
    uint8_t reg12 = 0;
    if (axp_read(0x12, &reg12) == ESP_OK)
    {
        ESP_LOGI(TAG, "AXP192 0x12 outputs: 0x%02X (bit6=EXTEN bit5=DCDC1 bit4=DCDC2 bit3=LDO3 bit2=LDO2 bit1=DCDC3)", reg12);
    }
    ESP_LOGI(TAG, "Power rails LDO2, DCDC3, EXTEN enabled");

    // SetLed(true) - turn on power LED
    ESP_RETURN_ON_ERROR(axp_update_bits(0x94, 0x02, false), TAG, "LED on");
    ESP_LOGI(TAG, "Power LED enabled");

    // Additional registers from M5Core2.begin()
    ESP_RETURN_ON_ERROR(axp_write(0x36, 0x4C), TAG, "wr 0x36");
    ESP_RETURN_ON_ERROR(axp_write(0x82, 0xFF), TAG, "wr 0x82 ADC enable");

    // SetLCDRSet sequence - configure GPIO and toggle reset
    uint8_t reg95 = 0;
    ESP_RETURN_ON_ERROR(axp_read(0x95, &reg95), TAG, "rd 0x95");
    reg95 = (reg95 & 0x72) | 0x84;
    ESP_RETURN_ON_ERROR(axp_write(0x95, reg95), TAG, "wr 0x95 GPIO config");

    // Reset LCD panel via AXP GPIO
    ESP_RETURN_ON_ERROR(axp_update_bits(0x96, 0x02, false), TAG, "LCD RST low");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(axp_update_bits(0x96, 0x02, true), TAG, "LCD RST high");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "LCD reset sequence completed");
    ESP_LOGI(TAG, "Core2 PMU: LCD rails enabled and reset toggled");
    done = true;
    return ESP_OK;
}

// Set or clear the AXP192 power LED (controlled by REG 0x94, bit1 inverted logic)
esp_err_t core2_pmu_set_power_led(bool led_on)
{
    // According to Core2 init sequence, clearing bit1 (0x02) turns LED ON
    // and setting it turns LED OFF.
    esp_err_t err = axp_update_bits(0x94, 0x02, !led_on);
    if (err == ESP_OK)
    {
        ESP_LOGI(TAG, "Power LED %s", led_on ? "ON" : "OFF");
    }
    return err;
}
