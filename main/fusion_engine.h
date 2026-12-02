#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "gnss_parser.h"
#include "rf_scanner.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    THREAT_NOMINAL  = 0,
    THREAT_ADVISORY = 1,
    THREAT_WARNING  = 2,
    THREAT_CRITICAL = 3,
} ghostwatch_threat_level_t;

/* Bitmask of active corroborated anomaly flags */
enum {
    ALERT_NONE              = 0,
    ALERT_RF_ANCHOR_SPOOF   = (1U << 0), /* GPS moved far, yet ambient Wi-Fi/802.15.4 didn't change */
    ALERT_GPS_FROZEN_REPLAY = (1U << 1), /* Ambient RF completely changed, yet GPS is frozen */
    ALERT_KINEMATIC_JUMP    = (1U << 2), /* Physically impossible position/altitude jump */
    ALERT_UNIFORM_SNR_SPOOF = (1U << 3), /* Flat/elevation-inverted C/N0 (single-antenna SDR spoof) */
    ALERT_CLOCK_JUMP        = (1U << 4), /* NMEA UTC time jumped vs ESP32-C6 monotonic clock */
    ALERT_CONSTELLATION_DRP = (1U << 5), /* Sudden C/N0 collapse or GPS-only takeover */
    ALERT_RF_24G_JAMMING    = (1U << 6), /* Broadband 2.4 GHz ED noise-floor surge */
};

typedef struct {
    uint16_t anchor_move_m;
    uint16_t max_speed_mps;
    uint8_t  jam_delta_db;
} fusion_thresholds_t;

typedef struct {
    ghostwatch_threat_level_t level;
    uint8_t  fused_score;          /* 0..100 overall threat index */
    uint32_t alert_flags;

    /* Individual detector sub-scores (0..100) */
    uint8_t  rf_disagree_score;
    uint8_t  kinematic_score;
    uint8_t  snr_uniformity_score;
    uint8_t  clock_score;
    uint8_t  constellation_score;
    uint8_t  rf_jam_score;

    /* Corroboration telemetry */
    float    gps_disp_from_ref_m;  /* Haversine displacement from RF-anchor reference point */
    float    last_step_speed_mps;  /* Implied speed between consecutive GPS fixes */
    float    rf_jaccard;           /* 0..1 similarity between reference and current RF anchors */
    uint8_t  rf_shared_anchors;
    uint8_t  rf_ref_anchors;
    bool     rf_ref_locked;

    /* Summary reason text */
    char     summary[96];
} ghostwatch_report_t;

typedef struct {
    /* Previous fix for kinematic delta */
    bool     has_prev_fix;
    double   prev_lat;
    double   prev_lon;
    float    prev_alt_m;
    uint64_t prev_fix_ms;

    /* Previous UTC clock for drift check */
    bool     has_prev_utc;
    uint32_t prev_utc_sec;
    uint64_t prev_utc_ms;

    /* Rolling sky baseline for sudden C/N0 drop or GPS-only takeover */
    float    ema_snr_mean;
    bool     had_multi_constellation;

    /* Reference RF Anchor checkpoint */
    bool     ref_valid;
    double   ref_lat;
    double   ref_lon;
    uint64_t ref_anchors[RF_MAX_ANCHORS];
    uint8_t  ref_anchor_count;
    uint64_t ref_ts_ms;

    /* Sticky decay counters so brief glitches don't false-alarm, while real attacks hold */
    uint8_t  spoof_hold_ticks;
} fusion_ctx_t;

/** Haversine distance in meters between two WGS84 lat/lon points. */
double fusion_haversine_m(double lat1, double lon1, double lat2, double lon2);

/** Initialize / reset fusion engine state. */
void fusion_init(fusion_ctx_t *ctx);

/** Run one 1 Hz multi-sensor fusion update. */
void fusion_evaluate(fusion_ctx_t *ctx,
                     const gnss_state_t *gnss,
                     const rf_snapshot_t *rf,
                     const fusion_thresholds_t *thr,
                     uint64_t now_ms,
                     ghostwatch_report_t *out);

/** Human-readable threat level string. */
const char *fusion_level_name(ghostwatch_threat_level_t lvl);

#ifdef __cplusplus
}
#endif
