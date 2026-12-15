#pragma once

/*
 * GhostWatch CSI Statistical Motion Model (4-Feature Robust DSP)
 *
 * Adapted to pure C99 from SquachWatch-CYD (https://github.com/skizzophrenic/SquachWatch-CYD)
 * and ESP32Marauder's CsiMotionModel (MIT License, Copyright (c) 2020 Just Call Me Koko,
 * https://github.com/justcallmekoko/ESP32Marauder).
 *
 * Measures 4 orthogonal channel features per sliding window:
 *   0. Subcarrier amplitude variance (normalized to cancel AGC gain steps)
 *   1. Consecutive-frame cosine decorrelation std
 *   2. Linear-detrended complex phase residual std (cancels CFO / STO drift)
 *   3. Consecutive-frame L1 amplitude shape change std
 *
 * Empty-room calibration computes per-feature Median + MAD (1.4826 * MAD),
 * fuses the 4 z-scores via median4(), and maps the 85th percentile of quiet
 * room noise onto the motion threshold for consistent 0..100 scoring.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CSI_MODEL_MAX_CARRIERS   64
#define CSI_MODEL_FEAT_COUNT     4
#define CSI_MODEL_MAX_CAL_WIN    24
#define CSI_MODEL_POSSIBLE_THR   12
#define CSI_MODEL_MOTION_THR     28

typedef enum {
    CSI_STATE_CAL = 0,       /* Empty-room baseline calibration in progress */
    CSI_STATE_LOWDATA = 1,   /* Insufficient packets/s or low link reliability */
    CSI_STATE_STILL = 2,     /* Quiet / stationary channel */
    CSI_STATE_POSSIBLE = 3,  /* Possible motion (single window or moderate z) */
    CSI_STATE_MOTION = 4,    /* Confirmed motion (2+ consecutive windows) */
} csi_model_state_t;

typedef struct {
    float    prev_re[CSI_MODEL_MAX_CARRIERS];
    float    prev_im[CSI_MODEL_MAX_CARRIERS];
    float    prev_norm[CSI_MODEL_MAX_CARRIERS];
    float    mag_sum[CSI_MODEL_MAX_CARRIERS];
    float    mag_sq_sum[CSI_MODEL_MAX_CARRIERS];
    float    feat_sum[3];
    float    feat_sq_sum[3];

    float    cal_features[CSI_MODEL_MAX_CAL_WIN][CSI_MODEL_FEAT_COUNT];
    float    feat_median[CSI_MODEL_FEAT_COUNT];
    float    feat_scale[CSI_MODEL_FEAT_COUNT];

    uint8_t  carrier_count;
    uint8_t  prev_carrier_count;
    uint8_t  cal_window_count;

    uint32_t started_ms;
    uint32_t calibration_ms;
    uint32_t window_ms;
    uint32_t window_started_ms;
    uint32_t last_tick_ms;
    uint32_t prev_accepted;
    uint32_t prev_dropped;

    float    rssi_mean;
    float    rssi_dev;
    float    smoothed_score;
    float    motion_thresh_z;

    float    live_z;
    float    live_median;
    float    live_scale;
    float    live_sum;
    uint32_t live_count;

    uint16_t window_samples;
    uint16_t pair_samples;
    uint16_t samples_per_sec;
    int8_t   last_rssi;

    uint8_t  motion_score;
    uint8_t  amp_score;
    uint8_t  phase_score;
    uint8_t  corr_score;
    uint8_t  reliability;
    uint8_t  motion_votes;
    uint8_t  still_votes;
    bool     calibrated;
    csi_model_state_t state;
} csi_motion_model_t;

/** Reset model and begin empty-room calibration (e.g. 15000 ms, 1000 ms window). */
void csi_model_reset(csi_motion_model_t *m, uint32_t now_ms,
                     uint32_t calibration_ms, uint32_t window_ms);

/**
 * Ingest one raw signed int8 (imag, real) CSI buffer (ESP32-C6 / ESP32-S3 format).
 * If tones > 64 (e.g., 256-byte HT40/HE capture), adjacent tone pairs are averaged
 * down to <= 64 bins so the entire channel bandwidth is represented.
 * Optional vis32 receives 32 normalized 0..100 subcarrier amplitude bins for HUD.
 */
void csi_model_add_sample(csi_motion_model_t *m, const int8_t *bytes, size_t len,
                          int8_t rssi, uint32_t now_ms, bool first_word_invalid,
                          uint8_t *vis32);

/** Advance window rollover, calibration completion, reliability & voting state. */
void csi_model_tick(csi_motion_model_t *m, uint32_t now_ms,
                    uint32_t accepted, uint32_t dropped);

/** Calibration progress 0..100%. */
uint8_t csi_model_cal_percent(const csi_motion_model_t *m, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
