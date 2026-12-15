#include "adv_audio.h"

#include <math.h>
#include "adv_keyboard.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "adv_aud";

/* Verified M5Stack Cardputer-Adv ES8311 + I2S pins (M5Unified.inl) */
#define ES8311_ADDR  0x18
#define PIN_I2S_BCK  41
#define PIN_I2S_WS   43
#define PIN_I2S_DOUT 42
#define SAMPLE_RATE  16000
#define CLICK_FRAMES 128 /* 8 ms @ 16 kHz */

static i2s_chan_handle_t s_tx = NULL;
static bool s_ready = false;
static int64_t s_last_click_ms = 0;
static int16_t s_click_buf[4][CLICK_FRAMES * 2]; /* stereo interleaved */

static void build_clicks(void)
{
    static const float freqs[4] = {1500.0f, 2100.0f, 2800.0f, 3500.0f};
    for (int t = 0; t < 4; t++) {
        for (int i = 0; i < CLICK_FRAMES; i++) {
            float env = 1.0f - ((float)i / (float)CLICK_FRAMES);
            int16_t s = (int16_t)(16000.0f * env * sinf(6.2831853f * freqs[t] * (float)i / (float)SAMPLE_RATE));
            s_click_buf[t][i * 2] = s;
            s_click_buf[t][i * 2 + 1] = s;
        }
    }
}

esp_err_t adv_audio_init(void)
{
    build_clicks();

    i2c_master_bus_handle_t bus = adv_i2c_get_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ES8311_ADDR,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t es = NULL;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &es) != ESP_OK) {
        return ESP_FAIL;
    }

    /* Exact M5Unified _speaker_enabled_cb_cardputer_adv register init sequence */
    static const uint8_t regs[][2] = {
        {0x00, 0x80}, /* CSM POWER ON */
        {0x01, 0xB5}, /* MCLK = BCLK */
        {0x02, 0x18}, /* MULT_PRE = 3 */
        {0x0D, 0x01}, /* Power up analog circuitry */
        {0x12, 0x00}, /* Power up DAC */
        {0x13, 0x10}, /* Enable HP/Speaker drive */
        {0x32, 0xBF}, /* DAC volume 0 dB */
        {0x37, 0x08}, /* Bypass DAC EQ */
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if (i2c_master_transmit(es, regs[i], 2, 50) != ESP_OK) {
            ok = false;
            break;
        }
    }
    i2c_master_bus_rm_device(es);
    if (!ok) {
        ESP_LOGW(TAG, "ES8311 not responding at 0x18; speaker audio disabled");
        return ESP_FAIL;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx, NULL);
    if (err != ESP_OK) return err;

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCK,
            .ws   = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din  = I2S_GPIO_UNUSED,
        },
    };
    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err != ESP_OK) return err;
    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) return err;

    s_ready = true;
    ESP_LOGI(TAG, "ES8311 + I2S1 ready (BCK=41 WS=43 DOUT=42)");
    return ESP_OK;
}

static void play_tier(int tier)
{
    if (!s_ready || !s_tx) return;
    if (tier < 0) tier = 0;
    if (tier > 3) tier = 3;
    size_t written = 0;
    i2s_channel_write(s_tx, s_click_buf[tier], sizeof(s_click_buf[tier]), &written, 20);
}

void adv_audio_geiger_tick(bool enabled, bool fox_active, int8_t rssi_dbm)
{
    if (!s_ready || !enabled || !fox_active) return;
    int clamped = rssi_dbm;
    if (clamped < -95) clamped = -95;
    if (clamped > -35) clamped = -35;
    int period_ms = 900 - ((clamped + 95) * 800) / 60; /* 900ms -> 100ms */
    int64_t now_ms = esp_timer_get_time() / 1000;
    if ((now_ms - s_last_click_ms) < period_ms) return;
    s_last_click_ms = now_ms;
    int tier = (clamped + 95) / 16;
    play_tier(tier);
}

void adv_audio_alert_beep(bool enabled)
{
    if (!s_ready || !enabled) return;
    play_tier(3);
    play_tier(2);
}

void adv_audio_vault_chime(bool enabled)
{
    if (!s_ready || !enabled) return;
    play_tier(0);
    play_tier(1);
    play_tier(2);
    play_tier(3);
}
