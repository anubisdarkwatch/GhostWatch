#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "csi_motion_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CSI_SUBCARRIERS_VIS  32
#define CSI_HISTORY_LEN      48
#define CSI_BREACH_LOG_MAX   12
#define CSI_MAX_TARGETS      4

typedef struct {
    uint32_t uptime_s;
    uint8_t  peak_score;
} csi_breach_t;

typedef struct {
    bool         enabled;
    bool         locked;
    uint8_t      target_mac[6];
    int8_t       target_rssi;
    uint8_t      motion_score;                  /* 0..100 fused MAD-calibrated motion index */
    bool         motion_alert;                  /* True when score >= tripwire threshold */
    uint8_t      tripwire_thresh;               /* Configurable threshold (default 45) */
    uint32_t     frames_rx;
    uint8_t      subcarrier_amp[CSI_SUBCARRIERS_VIS]; /* Latest normalized 0..100 amplitudes */
    uint8_t      history[CSI_HISTORY_LEN];      /* Rolling 1 Hz motion sparkline (oldest -> newest) */
    uint8_t      history_count;

    /* Upgraded 4-Feature Statistical CSI DSP Metrics (SquachWatch-CYD / Marauder) */
    uint8_t      state;                         /* csi_model_state_t: 0=CAL 1=LOW 2=STILL 3=MAYBE 4=MOTION */
    uint8_t      cal_pct;                       /* 0..100 empty-room calibration progress */
    uint8_t      reliability;                   /* 0..100 fused link quality score */
    bool         presence;                      /* 15s latched presence detection */
    uint8_t      target_count;                  /* 0..4 active multi-path transmitters */
    uint16_t     samples_per_sec;               /* Fused CSI sample rate (Hz) */
    uint8_t      amp_score;                     /* 0..100 amplitude variance z-score */
    uint8_t      phase_score;                   /* 0..100 detrended phase residual z-score */
    uint8_t      corr_score;                    /* 0..100 cosine decorrelation z-score */

    /* Multi-Path SCOPE Radar (per-transmitter live motion scores & RSSI) */
    uint8_t      path_score[CSI_MAX_TARGETS];
    int8_t       path_rssi[CSI_MAX_TARGETS];
    uint16_t     path_id[CSI_MAX_TARGETS];      /* Last 2 MAC bytes (0xAABB) */
    uint8_t      path_rel[CSI_MAX_TARGETS];

    /* Armable Perimeter / Hotel-Room Tripwire Sentry Mode */
    bool         sentry_armed;
    uint8_t      sentry_arming_s;               /* 5..1s exit countdown before armed */
    bool         sentry_breach_active;          /* True if breach detected within last 8s */
    uint16_t     breach_count;
    uint32_t     last_breach_uptime_s;
    uint8_t      last_breach_peak;
    csi_breach_t breaches[CSI_BREACH_LOG_MAX];
    uint8_t      breach_log_count;
} csi_radar_snapshot_t;

/** Enable ESP32-C6 Wi-Fi 6 Channel State Information passive motion radar. */
esp_err_t csi_radar_init(void);

/** Reset target locks & trigger fresh 15s empty-room MAD calibration. */
void csi_radar_recalibrate(void);

/** Set tripwire alert threshold (10..95). */
void csi_radar_set_threshold(uint8_t thresh);

/** Arm or disarm CSI Perimeter Tripwire Sentry mode (5s exit delay when arming). */
void csi_radar_set_sentry(bool armed);

/** Toggle CSI Perimeter Tripwire Sentry mode. */
void csi_radar_toggle_sentry(void);

/** Clear recorded breach history counter. */
void csi_radar_clear_breaches(void);

/** Returns true when CSI Sentry is armed and wants the Wi-Fi radio parked (skip multi-ch scan). */
bool csi_radar_hold_channel(void);

/** Advance 1 Hz sparkline, multi-target fusion, sentry countdown & breach detection. */
void csi_radar_tick_1hz(void);

/** Thread-safe snapshot for Web UI, CLI, and Companion bridge. */
void csi_radar_get_snapshot(csi_radar_snapshot_t *out);

#ifdef __cplusplus
}
#endif
