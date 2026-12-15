#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "csi_motion_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     active;
    uint8_t  channel;
    uint8_t  motion_score;
    uint8_t  state;        /* csi_model_state_t */
    uint8_t  cal_pct;
    uint8_t  reliability;
    bool     presence;
    uint8_t  target_count;
    uint16_t samples_per_sec;
    uint8_t  amp_score;
    uint8_t  phase_score;
    uint8_t  corr_score;
} adv_csi_snap_t;

/** Initialize ESP32-S3 hardware CSI subsystem (idle until activated). */
void adv_csi_init(void);

/** Activate or deactivate native ESP32-S3 hardware CSI on the given 2.4 GHz channel (1..13). */
void adv_csi_set_active(bool active, uint8_t channel);

/** True while native S3 hardware CSI owns the Wi-Fi radio. */
bool adv_csi_is_active(void);

/** Trigger a fresh 15s empty-room MAD calibration on all active targets. */
void adv_csi_recalibrate(void);

/** Advance 1 Hz multi-target fusion & populate snapshot. */
void adv_csi_tick_1hz(adv_csi_snap_t *out);

#ifdef __cplusplus
}
#endif
