#include "led_status.h"

#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "led_stat";

#define MAX_LEDS 16
#define RMT_RES_HZ 10000000 /* 10 MHz -> 100 ns/tick */

static rmt_channel_handle_t s_rmt_chan = NULL;
static rmt_encoder_handle_t s_bytes_enc = NULL;
static uint8_t s_led_count = 3;
static ghostwatch_led_mode_t s_mode = LED_MODE_NORMAL;
static uint8_t s_grb_buf[MAX_LEDS * 3];

static void set_pixel(uint8_t idx, uint8_t r, uint8_t g, uint8_t b, uint8_t scale)
{
    if (idx >= s_led_count || idx >= MAX_LEDS) return;
    s_grb_buf[idx * 3 + 0] = (uint8_t)(((uint16_t)g * scale) / 255U);
    s_grb_buf[idx * 3 + 1] = (uint8_t)(((uint16_t)r * scale) / 255U);
    s_grb_buf[idx * 3 + 2] = (uint8_t)(((uint16_t)b * scale) / 255U);
}

static void flush_leds(void)
{
    if (!s_rmt_chan || !s_bytes_enc) return;
    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,
        .flags.eot_level = 0,
    };
    if (rmt_transmit(s_rmt_chan, s_bytes_enc, s_grb_buf, s_led_count * 3, &tx_cfg) == ESP_OK) {
        rmt_tx_wait_all_done(s_rmt_chan, 50);
    }
}

esp_err_t led_status_init(void)
{
    const ghostwatch_config_t *cfg = board_config_get();
    s_mode = (ghostwatch_led_mode_t)cfg->led_mode;
    s_led_count = (cfg->led_count >= 1 && cfg->led_count <= MAX_LEDS) ? cfg->led_count : 3;

    if (cfg->led_pin < 0) {
        ESP_LOGW(TAG, "RGB LED disabled (pin=-1)");
        return ESP_OK;
    }

    rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = (gpio_num_t)cfg->led_pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&chan_cfg, &s_rmt_chan);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RMT channel init failed on GPIO%d: %s", cfg->led_pin, esp_err_to_name(err));
        return err;
    }

    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = {
            .level0 = 1, .duration0 = 4, /* 400 ns */
            .level1 = 0, .duration1 = 8, /* 800 ns */
        },
        .bit1 = {
            .level0 = 1, .duration0 = 8, /* 800 ns */
            .level1 = 0, .duration1 = 4, /* 400 ns */
        },
        .flags.msb_first = 1,
    };
    err = rmt_new_bytes_encoder(&enc_cfg, &s_bytes_enc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RMT encoder init failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(rmt_enable(s_rmt_chan));

    /* Boot sweep: cyan -> green -> ready */
    memset(s_grb_buf, 0, sizeof(s_grb_buf));
    for (uint8_t i = 0; i < s_led_count; i++) {
        set_pixel(i, 0, 220, 255, 60);
    }
    flush_leds();
    ESP_LOGI(TAG, "WS2812B threat gauge ready (%u LEDs on GPIO%d)", s_led_count, cfg->led_pin);
    return ESP_OK;
}

void led_status_set_mode(ghostwatch_led_mode_t mode)
{
    s_mode = mode;
    if (mode == LED_MODE_STEALTH) {
        memset(s_grb_buf, 0, sizeof(s_grb_buf));
        flush_leds();
    }
}

esp_err_t led_status_test_pin(int8_t gpio_pin)
{
    if (gpio_pin < 0 || gpio_pin > 23 || gpio_pin == 12 || gpio_pin == 13) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_rmt_chan) {
        rmt_disable(s_rmt_chan);
        rmt_del_channel(s_rmt_chan);
        s_rmt_chan = NULL;
    }
    rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = (gpio_num_t)gpio_pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&chan_cfg, &s_rmt_chan);
    if (err != ESP_OK) return err;
    if (!s_bytes_enc) {
        rmt_bytes_encoder_config_t enc_cfg = {
            .bit0 = { .level0 = 1, .duration0 = 4, .level1 = 0, .duration1 = 8 },
            .bit1 = { .level0 = 1, .duration0 = 8, .level1 = 0, .duration1 = 4 },
            .flags.msb_first = 1,
        };
        err = rmt_new_bytes_encoder(&enc_cfg, &s_bytes_enc);
        if (err != ESP_OK) return err;
    }
    err = rmt_enable(s_rmt_chan);
    if (err != ESP_OK) return err;

    /* Flash Red / Green / Blue across the 3 LEDs so it's unmistakable */
    set_pixel(0, 255, 0, 0, 140);
    set_pixel(1, 0, 255, 0, 140);
    set_pixel(2, 0, 0, 255, 140);
    flush_leds();
    return ESP_OK;
}

void led_status_update(const ghostwatch_report_t *rep,
                       const gnss_state_t *gnss,
                       const rf_snapshot_t *rf,
                       uint32_t anim_tick)
{
    if (!s_rmt_chan || !rep || !gnss || !rf) return;

    if (s_mode == LED_MODE_STEALTH) {
        memset(s_grb_buf, 0, sizeof(s_grb_buf));
        flush_leds();
        return;
    }

    uint8_t scale = (s_mode == LED_MODE_BRIGHT) ? 160 : 48;
    bool blink_on = (anim_tick & 1U) != 0;

    /* LED 0: GNSS Sky / Kinematics / Uniform-SNR Spoof */
    if (rep->alert_flags & (ALERT_KINEMATIC_JUMP | ALERT_UNIFORM_SNR_SPOOF | ALERT_CLOCK_JUMP)) {
        set_pixel(0, blink_on ? 255 : 40, 0, 0, scale);
    } else if (rep->alert_flags & ALERT_CONSTELLATION_DRP) {
        set_pixel(0, 255, 130, 0, scale);
    } else if (!gnss->has_fix) {
        set_pixel(0, 0, 40, blink_on ? 255 : 60, scale);
    } else {
        set_pixel(0, 0, 220, 30, scale);
    }

    /* LED 1: RF Anchor Corroboration (Wi-Fi + 802.15.4 vs GPS) */
    if (rep->alert_flags & (ALERT_RF_ANCHOR_SPOOF | ALERT_GPS_FROZEN_REPLAY)) {
        set_pixel(1, blink_on ? 255 : 30, 0, blink_on ? 20 : 0, scale);
    } else if (!rep->rf_ref_locked) {
        set_pixel(1, 0, 140, 200, scale);
    } else {
        set_pixel(1, 0, 220, 40, scale);
    }

    /* LED 2: 2.4 GHz 802.15.4 ED Noise Floor / Broadband Jamming */
    if (rep->alert_flags & ALERT_RF_24G_JAMMING) {
        set_pixel(2, blink_on ? 255 : 50, 0, blink_on ? 180 : 30, scale);
    } else if (rf->ed_elevated_channels >= 3) {
        set_pixel(2, 240, 140, 0, scale);
    } else if (!rf->ed_baseline_ready) {
        set_pixel(2, 40, 40, 120, scale);
    } else {
        set_pixel(2, 0, 140, 30, scale);
    }

    /* Mirror overall threat color onto any extra LEDs (>3) */
    for (uint8_t i = 3; i < s_led_count; i++) {
        if (rep->level == THREAT_CRITICAL) set_pixel(i, blink_on ? 255 : 0, 0, 0, scale);
        else if (rep->level == THREAT_WARNING) set_pixel(i, 255, 120, 0, scale);
        else set_pixel(i, 0, 160, 20, scale);
    }

    flush_leds();
}
