#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "csi_motion_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_CSI_MAX_PATHS    4
#define ADV_CSI_VITALS_WAVE  48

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

    /* SCOPE multi-path radar (4 tracked transmitters) */
    uint8_t  path_score[ADV_CSI_MAX_PATHS];
    int8_t   path_rssi[ADV_CSI_MAX_PATHS];
    uint16_t path_id[ADV_CSI_MAX_PATHS];

    /* Experimental VITALS chest-breathing estimator (20 Hz envelope autocorrelation) */
    uint8_t  vitals_bpm;   /* 0 when locked-out/unsettled, else 7..33 BPM */
    uint8_t  vitals_conf;  /* 0..100 autocorrelation periodicity score */
    uint8_t  vitals_wave[ADV_CSI_VITALS_WAVE]; /* 0..100 scrolling breath waveform */
    uint8_t  vitals_wave_len;
} adv_csi_snap_t;

/** Initialize ESP32-S3 hardware CSI subsystem (idle until activated). */
void adv_csi_init(void);

/** Activate or deactivate native ESP32-S3 hardware CSI on the given 2.4 GHz channel (1..13). */
void adv_csi_set_active(bool active, uint8_t channel);

/** True while native S3 hardware CSI owns the Wi-Fi radio. */
bool adv_csi_is_active(void);

/** Trigger a fresh 15s empty-room MAD calibration on all active targets. */
void adv_csi_recalibrate(void);

/** Advance 1 Hz multi-target fusion, SCOPE paths, & VITALS breathing estimator. */
void adv_csi_tick_1hz(adv_csi_snap_t *out);

#ifdef __cplusplus
}
#endif
