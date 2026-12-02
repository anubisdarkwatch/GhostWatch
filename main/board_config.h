#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LED_MODE_STEALTH = 0,
    LED_MODE_NORMAL  = 1,
    LED_MODE_BRIGHT  = 2,
} ghostwatch_led_mode_t;

typedef struct {
    int8_t  gps_uart_num;
    int8_t  gps_rx_pin;
    int8_t  gps_tx_pin;
    int32_t gps_baud;

    int8_t  led_pin;
    uint8_t led_count;
    uint8_t led_mode;

    int8_t  sd_cs_pin;
    int8_t  sd_clk_pin;
    int8_t  sd_mosi_pin;
    int8_t  sd_miso_pin;

    bool    ap_autostart;
    char    ap_ssid[33];
    char    ap_pass[65];

    uint16_t anchor_move_m;
    uint16_t max_speed_mps;
    uint8_t  jam_delta_db;
} ghostwatch_config_t;

/** Load configuration from NVS, falling back to Kconfig defaults. */
esp_err_t board_config_init(void);

/** Get immutable pointer to active configuration. */
const ghostwatch_config_t *board_config_get(void);

/** Mutable accessor for CLI / Web UI updates (call board_config_save to persist). */
ghostwatch_config_t *board_config_get_mut(void);

/** Persist current configuration to NVS. */
esp_err_t board_config_save(void);

/** Reset configuration to compile-time Kconfig defaults and persist. */
esp_err_t board_config_reset_defaults(void);

/** Set a single named pin or numeric setting by key. Returns true on success. */
bool board_config_set_by_name(const char *key, int32_t value);

#ifdef __cplusplus
}
#endif
