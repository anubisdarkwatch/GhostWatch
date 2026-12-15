#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ADV_ACT_NONE = 0,
    ADV_ACT_TAB_0,
    ADV_ACT_TAB_1,
    ADV_ACT_TAB_2,
    ADV_ACT_TAB_3,
    ADV_ACT_TAB_4,
    ADV_ACT_TAB_5,
    ADV_ACT_TAB_6,
    ADV_ACT_PREV,
    ADV_ACT_NEXT,
    ADV_ACT_UP,
    ADV_ACT_DOWN,
    ADV_ACT_ENTER,
    ADV_ACT_SIM,
    ADV_ACT_ZONE,
    ADV_ACT_MUTE,
    ADV_ACT_RECAL,
    ADV_ACT_CLEAR,
    ADV_ACT_STOP,
    ADV_ACT_UART_CYCLE,
    ADV_ACT_KEY_B,
    ADV_ACT_KEY_A,
    ADV_ACT_VIEW,
    ADV_ACT_PRIVACY,
    ADV_ACT_WATCH,
    ADV_ACT_IGNORE,
    ADV_ACT_ESC,
} adv_action_t;

/** Initialize shared internal I2C bus (SDA=8, SCL=9) and TCA8418 keyboard (0x34) + G0 button. */
esp_err_t adv_keyboard_init(void);

/** Return shared internal I2C bus handle (used by ES8311 audio codec on 0x18). */
i2c_master_bus_handle_t adv_i2c_get_bus(void);

/** Poll for next decoded keyboard/button action (non-blocking). */
adv_action_t adv_keyboard_poll(void);

/** Poll for raw character ('0'..'9', '\n', '\b', '`') during PIN lock/setup. */
char adv_keyboard_poll_char(void);

#ifdef __cplusplus
}
#endif
