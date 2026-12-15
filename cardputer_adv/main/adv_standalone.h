#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize ESP32-S3 Wi-Fi STA scanner & load NVS RF Fingerprint Zones. */
esp_err_t adv_standalone_init(gw_state_t *st);

/** Run 1 Hz Standalone update (Wi-Fi scan harvest, spectrum, sentry, zones, sims, fusion). Returns true on new alert. */
bool adv_standalone_step_1hz(gw_state_t *st);

/** Refresh local Wi-Fi emitter list even while C6 board is connected (so Foxhunt can pick any MAC). */
void adv_standalone_refresh_emitters(gw_state_t *st);

/** Actions in Standalone mode */
void adv_standalone_cycle_sim(gw_state_t *st);
bool adv_standalone_save_zone(gw_state_t *st, char *saved_name_out, size_t out_sz);
void adv_standalone_toggle_sentry(void);
bool adv_standalone_is_sentry_armed(void);
uint8_t adv_standalone_best_channel(void);
void adv_standalone_clear_breaches(gw_state_t *st);
void adv_standalone_recal_motion(void);
void adv_standalone_reset_baseline(void);
void adv_standalone_reload_zones(gw_state_t *st);

#ifdef __cplusplus
}
#endif
