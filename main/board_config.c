#include "board_config.h"

#include <string.h>
#include <strings.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "board_cfg";
static const char *NVS_NS = "ghostwatch";
static const char *NVS_KEY_BLOB = "cfg_v2";

static ghostwatch_config_t s_cfg;

static void apply_kconfig_defaults(ghostwatch_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->gps_uart_num  = CONFIG_GHOSTWATCH_GPS_UART_NUM;
    c->gps_rx_pin    = CONFIG_GHOSTWATCH_GPS_RX_PIN;
    c->gps_tx_pin    = CONFIG_GHOSTWATCH_GPS_TX_PIN;
    c->gps_baud      = CONFIG_GHOSTWATCH_GPS_BAUD;

    c->led_pin       = CONFIG_GHOSTWATCH_LED_PIN;
    c->led_count     = CONFIG_GHOSTWATCH_LED_COUNT;
    c->led_mode      = LED_MODE_NORMAL;

    c->sd_cs_pin     = CONFIG_GHOSTWATCH_SD_CS_PIN;
    c->sd_clk_pin    = CONFIG_GHOSTWATCH_SD_CLK_PIN;
    c->sd_mosi_pin   = CONFIG_GHOSTWATCH_SD_MOSI_PIN;
    c->sd_miso_pin   = CONFIG_GHOSTWATCH_SD_MISO_PIN;

#ifdef CONFIG_GHOSTWATCH_AP_AUTOSTART
    c->ap_autostart  = true;
#else
    c->ap_autostart  = false;
#endif
    strncpy(c->ap_ssid, CONFIG_GHOSTWATCH_AP_SSID, sizeof(c->ap_ssid) - 1);
    strncpy(c->ap_pass, CONFIG_GHOSTWATCH_AP_PASS, sizeof(c->ap_pass) - 1);

    c->anchor_move_m = CONFIG_GHOSTWATCH_ANCHOR_MOVE_M;
    c->max_speed_mps = CONFIG_GHOSTWATCH_MAX_SPEED_MPS;
    c->jam_delta_db  = CONFIG_GHOSTWATCH_JAM_DELTA_DB;
}

esp_err_t board_config_init(void)
{
    apply_kconfig_defaults(&s_cfg);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(s_cfg);
        ghostwatch_config_t loaded;
        err = nvs_get_blob(h, NVS_KEY_BLOB, &loaded, &len);
        if (err == ESP_OK && len == sizeof(s_cfg)) {
            s_cfg = loaded;
            ESP_LOGI(TAG, "Loaded saved pinout/config from NVS");
        }
        nvs_close(h);
    } else {
        ESP_LOGI(TAG, "Using default Kconfig pinout (no saved NVS config yet)");
    }

    ESP_LOGI(TAG, "GPS UART%d RX=%d TX=%d @%ld | LED GPIO%d (%u) | SD CS=%d CLK=%d MOSI=%d MISO=%d",
             s_cfg.gps_uart_num, s_cfg.gps_rx_pin, s_cfg.gps_tx_pin, (long)s_cfg.gps_baud,
             s_cfg.led_pin, s_cfg.led_count,
             s_cfg.sd_cs_pin, s_cfg.sd_clk_pin, s_cfg.sd_mosi_pin, s_cfg.sd_miso_pin);
    return ESP_OK;
}

const ghostwatch_config_t *board_config_get(void)
{
    return &s_cfg;
}

ghostwatch_config_t *board_config_get_mut(void)
{
    return &s_cfg;
}

esp_err_t board_config_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, NVS_KEY_BLOB, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Saved config to NVS (%s)", esp_err_to_name(err));
    return err;
}

esp_err_t board_config_reset_defaults(void)
{
    apply_kconfig_defaults(&s_cfg);
    return board_config_save();
}

static bool valid_c6_gpio(int32_t pin)
{
    // ESP32-C6 usable GPIOs: -1 (disabled), 0..23 (24..30 are internal SPI flash)
    return (pin >= -1 && pin <= 23);
}

bool board_config_set_by_name(const char *key, int32_t value)
{
    if (!key) return false;

    if (strcasecmp(key, "gps_rx") == 0 && valid_c6_gpio(value)) {
        s_cfg.gps_rx_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "gps_tx") == 0 && valid_c6_gpio(value)) {
        s_cfg.gps_tx_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "gps_baud") == 0 && value >= 4800 && value <= 921600) {
        s_cfg.gps_baud = value;
        return true;
    }
    if (strcasecmp(key, "led") == 0 && valid_c6_gpio(value)) {
        s_cfg.led_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "led_count") == 0 && value >= 1 && value <= 16) {
        s_cfg.led_count = (uint8_t)value;
        return true;
    }
    if (strcasecmp(key, "sd_cs") == 0 && valid_c6_gpio(value)) {
        s_cfg.sd_cs_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "sd_clk") == 0 && valid_c6_gpio(value)) {
        s_cfg.sd_clk_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "sd_mosi") == 0 && valid_c6_gpio(value)) {
        s_cfg.sd_mosi_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "sd_miso") == 0 && valid_c6_gpio(value)) {
        s_cfg.sd_miso_pin = (int8_t)value;
        return true;
    }
    if (strcasecmp(key, "anchor_move_m") == 0 && value >= 30 && value <= 5000) {
        s_cfg.anchor_move_m = (uint16_t)value;
        return true;
    }
    if (strcasecmp(key, "max_speed_mps") == 0 && value >= 10 && value <= 400) {
        s_cfg.max_speed_mps = (uint16_t)value;
        return true;
    }
    if (strcasecmp(key, "jam_delta_db") == 0 && value >= 4 && value <= 50) {
        s_cfg.jam_delta_db = (uint8_t)value;
        return true;
    }
    return false;
}
