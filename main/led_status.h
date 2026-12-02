#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "board_config.h"
#include "fusion_engine.h"
#include "gnss_parser.h"
#include "rf_scanner.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize native RMT WS2812B driver for the Ghost Board's 3 RGB LEDs. */
esp_err_t led_status_init(void);

/** Change brightness/stealth mode at runtime. */
void led_status_set_mode(ghostwatch_led_mode_t mode);

/** Re-initialize WS2812B output on a new GPIO at runtime and flash a bright test pattern. */
esp_err_t led_status_test_pin(int8_t gpio_pin);

/** Update the 3 RGB threat indicators from the latest telemetry snapshot. */
void led_status_update(const ghostwatch_report_t *rep,
                       const gnss_state_t *gnss,
                       const rf_snapshot_t *rf,
                       uint32_t anim_tick);

#ifdef __cplusplus
}
#endif
