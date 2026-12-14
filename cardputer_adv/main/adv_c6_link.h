#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start UART1 C6 board link task (auto-probes EXT 13/15, 15/13, Grove 2/1, 1/2 @ 115200). */
esp_err_t adv_c6_link_init(gw_state_t *state, SemaphoreHandle_t mutex);

/** Send a CMD:* control line to the attached C6 board. */
void adv_c6_link_send_cmd(const char *cmd);

/** Change UART pin preset (GW_UART_AUTO or explicit pin pair). */
void adv_c6_link_set_preset(gw_uart_preset_t preset);

/** Human-readable label for a UART preset. */
const char *adv_c6_uart_name(gw_uart_preset_t preset);

#ifdef __cplusplus
}
#endif
