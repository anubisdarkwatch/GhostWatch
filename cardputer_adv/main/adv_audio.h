#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize ES8311 codec (I2C 0x18) + I2S_NUM_1 (BCK=41, WS=43, DOUT=42) for Geiger clicks. */
esp_err_t adv_audio_init(void);

/** Non-blocking Geiger click cadence driver (call from main loop). */
void adv_audio_geiger_tick(bool enabled, bool fox_active, int8_t rssi_dbm);

/** Play a short alert beep (e.g. CSI Perimeter Sentry breach). */
void adv_audio_alert_beep(bool enabled);

/** Play retro 3-note Konami Vault unlock chime. */
void adv_audio_vault_chime(bool enabled);

#ifdef __cplusplus
}
#endif
