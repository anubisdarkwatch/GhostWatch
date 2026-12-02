#include "fusion_engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint8_t clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 100) return 100;
    return (uint8_t)v;
}

double fusion_haversine_m(double lat1, double lon1, double lat2, double lon2)
{
    const double R = 6371000.0;
    double dlat = (lat2 - lat1) * (M_PI / 180.0);
    double dlon = (lon2 - lon1) * (M_PI / 180.0);
    double rlat1 = lat1 * (M_PI / 180.0);
    double rlat2 = lat2 * (M_PI / 180.0);

    double a = sin(dlat * 0.5) * sin(dlat * 0.5) +
               cos(rlat1) * cos(rlat2) * sin(dlon * 0.5) * sin(dlon * 0.5);
    double c = 2.0 * atan2(sqrt(a), sqrt(fmax(0.0, 1.0 - a)));
    return R * c;
}

void fusion_init(fusion_ctx_t *ctx)
{
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
}

static uint8_t extract_anchor_ids(const rf_snapshot_t *rf, uint64_t out_ids[RF_MAX_ANCHORS])
{
    uint8_t n = 0;
    if (!rf) return 0;
    for (uint8_t i = 0; i < rf->anchor_count && n < RF_MAX_ANCHORS; i++) {
        /* Prefer reasonably strong, stable landmarks (> -90 dBm) */
        if (rf->anchors[i].rssi_dbm >= -92) {
            out_ids[n++] = rf->anchors[i].id;
        }
    }
    return n;
}

void fusion_evaluate(fusion_ctx_t *ctx,
                     const gnss_state_t *gnss,
                     const rf_snapshot_t *rf,
                     const fusion_thresholds_t *thr,
                     uint64_t now_ms,
                     ghostwatch_report_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!ctx || !gnss || !rf || !thr) return;

    uint64_t cur_ids[RF_MAX_ANCHORS];
    uint8_t cur_cnt = extract_anchor_ids(rf, cur_ids);

    /* --------------------------------------------------------------------
     * 1. RF-ANCHOR CORROBORATION (The core GhostWatch differentiator!)
     *    Compare GPS movement against physical Wi-Fi + 802.15.4 landmark churn.
     * -------------------------------------------------------------------- */
    if (gnss->has_fix && cur_cnt >= 3) {
        if (!ctx->ref_valid) {
            /* Lock initial RF-GNSS reference checkpoint */
            ctx->ref_valid = true;
            ctx->ref_lat = gnss->lat_deg;
            ctx->ref_lon = gnss->lon_deg;
            memcpy(ctx->ref_anchors, cur_ids, cur_cnt * sizeof(uint64_t));
            ctx->ref_anchor_count = cur_cnt;
            ctx->ref_ts_ms = now_ms;
        }

        uint8_t shared = 0;
        float jaccard = rf_anchor_jaccard(ctx->ref_anchors, ctx->ref_anchor_count,
                                          cur_ids, cur_cnt, &shared);
        double disp_m = fusion_haversine_m(ctx->ref_lat, ctx->ref_lon,
                                           gnss->lat_deg, gnss->lon_deg);

        out->rf_ref_locked = true;
        out->rf_ref_anchors = ctx->ref_anchor_count;
        out->rf_shared_anchors = shared;
        out->rf_jaccard = jaccard;
        out->gps_disp_from_ref_m = (float)disp_m;

        /* Case A: GPS claims large displacement, yet ambient RF landmarks stayed the same! */
        if (disp_m >= (double)thr->anchor_move_m && jaccard >= 0.55f && shared >= 2) {
            int score = 60 + (int)((jaccard - 0.50f) * 80.0f);
            if (disp_m > (double)thr->anchor_move_m * 3.0) score += 15;
            out->rf_disagree_score = clamp_u8(score);
            out->alert_flags |= ALERT_RF_ANCHOR_SPOOF;
        }
        /* Case B: Ambient RF completely turned over (<15% overlap), yet GPS is frozen < 15m */
        else if (disp_m < 15.0 && jaccard < 0.15f && ctx->ref_anchor_count >= 5 && cur_cnt >= 5 &&
                 (now_ms - ctx->ref_ts_ms) > 15000ULL) {
            out->rf_disagree_score = 72;
            out->alert_flags |= ALERT_GPS_FROZEN_REPLAY;
        }
        /* Case C: Legitimate physical travel (both GPS moved AND RF landmarks turned over).
         * Advance the reference checkpoint cleanly! */
        else if (disp_m >= (double)thr->anchor_move_m && jaccard < 0.35f) {
            ctx->ref_lat = gnss->lat_deg;
            ctx->ref_lon = gnss->lon_deg;
            memcpy(ctx->ref_anchors, cur_ids, cur_cnt * sizeof(uint64_t));
            ctx->ref_anchor_count = cur_cnt;
            ctx->ref_ts_ms = now_ms;
        }
    } else if (ctx->ref_valid) {
        out->rf_ref_locked = true;
        out->rf_ref_anchors = ctx->ref_anchor_count;
    }

    /* --------------------------------------------------------------------
     * 2. KINEMATIC IMPOSSIBILITY CHECK (Teleportation / Altitude Jump)
     * -------------------------------------------------------------------- */
    if (gnss->has_fix) {
        if (ctx->has_prev_fix && now_ms > ctx->prev_fix_ms) {
            double dt_s = (double)(now_ms - ctx->prev_fix_ms) / 1000.0;
            if (dt_s >= 0.5 && dt_s <= 10.0) {
                double step_m = fusion_haversine_m(ctx->prev_lat, ctx->prev_lon,
                                                   gnss->lat_deg, gnss->lon_deg);
                double speed = step_m / dt_s;
                double dalt = fabs((double)gnss->alt_m - (double)ctx->prev_alt_m) / dt_s;
                out->last_step_speed_mps = (float)speed;

                if (speed > (double)thr->max_speed_mps) {
                    int s = 55 + (int)((speed - thr->max_speed_mps) * 0.6);
                    out->kinematic_score = clamp_u8(s);
                    out->alert_flags |= ALERT_KINEMATIC_JUMP;
                } else if (dalt > 45.0) {
                    out->kinematic_score = 65;
                    out->alert_flags |= ALERT_KINEMATIC_JUMP;
                }
            }
        }
        ctx->has_prev_fix = true;
        ctx->prev_lat = gnss->lat_deg;
        ctx->prev_lon = gnss->lon_deg;
        ctx->prev_alt_m = gnss->alt_m;
        ctx->prev_fix_ms = now_ms;
    }

    /* --------------------------------------------------------------------
     * 3. UNIFORM / ELEVATION-INVERTED C/N0 (Single-Antenna SDR Spoofer)
     *    Real sky: low-elevation SVs (~10-25 deg) suffer atmospheric/multipath
     *    attenuation and are 8-18 dB weaker than zenith SVs (>55 deg).
     *    A HackRF/BladeRF spoofer transmits all PRNs at equal power!
     * -------------------------------------------------------------------- */
    if (gnss->tracked_with_snr >= 6 &&
        gnss->low_elev_count >= 2 &&
        gnss->high_elev_count >= 2) {
        float elev_diff = gnss->high_elev_snr_mean - gnss->low_elev_snr_mean;
        if (gnss->snr_stddev < 2.2f && gnss->snr_mean >= 36.0f) {
            int s = 75 + (int)((2.2f - gnss->snr_stddev) * 12.0f);
            out->snr_uniformity_score = clamp_u8(s);
            out->alert_flags |= ALERT_UNIFORM_SNR_SPOOF;
        } else if (elev_diff < 2.0f && gnss->snr_mean >= 35.0f && gnss->snr_stddev < 3.5f) {
            out->snr_uniformity_score = 62;
            out->alert_flags |= ALERT_UNIFORM_SNR_SPOOF;
        }
    }

    /* --------------------------------------------------------------------
     * 4. UTC CLOCK vs MONOTONIC DRIFT CHECK
     * -------------------------------------------------------------------- */
    if (gnss->utc_valid) {
        if (ctx->has_prev_utc && now_ms > ctx->prev_utc_ms) {
            int32_t dt_mono = (int32_t)((now_ms - ctx->prev_utc_ms + 500ULL) / 1000ULL);
            int32_t dt_utc = (int32_t)gnss->utc_time_sec - (int32_t)ctx->prev_utc_sec;
            /* Handle midnight wrap */
            if (dt_utc < -43200) dt_utc += 86400;
            if (dt_utc >  43200) dt_utc -= 86400;

            int32_t err_s = dt_utc - dt_mono;
            if (err_s < 0) err_s = -err_s;

            if (dt_mono > 0 && dt_mono <= 15 && err_s >= 4) {
                out->clock_score = clamp_u8(50 + err_s * 5);
                out->alert_flags |= ALERT_CLOCK_JUMP;
            }
        }
        ctx->has_prev_utc = true;
        ctx->prev_utc_sec = gnss->utc_time_sec;
        ctx->prev_utc_ms = now_ms;
    }

    /* --------------------------------------------------------------------
     * 5. CONSTELLATION DIVERGENCE & L1 C/N0 COLLAPSE (Jamming / GPS-only Spoof)
     * -------------------------------------------------------------------- */
    uint8_t non_gps = gnss->glonass_tracked + gnss->beidou_tracked + gnss->galileo_tracked;
    if (gnss->gps_tracked >= 3 && non_gps >= 2) {
        ctx->had_multi_constellation = true;
    }

    if (gnss->tracked_with_snr >= 3) {
        if (ctx->ema_snr_mean < 1.0f) {
            ctx->ema_snr_mean = gnss->snr_mean;
        } else {
            float drop = ctx->ema_snr_mean - gnss->snr_mean;
            if (drop >= 9.0f) {
                out->constellation_score = clamp_u8(55 + (int)((drop - 9.0f) * 4.0f));
                out->alert_flags |= ALERT_CONSTELLATION_DRP;
            } else if (drop < 4.0f) {
                ctx->ema_snr_mean = ctx->ema_snr_mean * 0.92f + gnss->snr_mean * 0.08f;
            }
        }
    }

    /* Classic low-cost GPS-L1-only SDR spoofer pushes GPS high while GLONASS/BeiDou vanish */
    if (ctx->had_multi_constellation && gnss->gps_tracked >= 6 && non_gps == 0 && gnss->gps_snr_mean >= 42.0f) {
        uint8_t s = 70;
        if (s > out->constellation_score) out->constellation_score = s;
        out->alert_flags |= ALERT_CONSTELLATION_DRP;
    }

    /* --------------------------------------------------------------------
     * 6. 2.4 GHz BROADBAND JAMMING (IEEE 802.15.4 16-Channel ED Surge)
     * -------------------------------------------------------------------- */
    if (rf->ed_baseline_ready) {
        if (rf->ed_elevated_channels >= 6 || rf->ed_mean_delta_db >= (float)thr->jam_delta_db) {
            int s = 50 + (int)rf->ed_elevated_channels * 3 +
                    (int)fmaxf(0.0f, rf->ed_mean_delta_db - (float)thr->jam_delta_db) * 2;
            out->rf_jam_score = clamp_u8(s);
            out->alert_flags |= ALERT_RF_24G_JAMMING;
        }
    }

    /* --------------------------------------------------------------------
     * FUSED THREAT SCORING (Corroborated multi-sensor boost)
     * -------------------------------------------------------------------- */
    uint8_t max_sub = out->rf_disagree_score;
    if (out->kinematic_score > max_sub)       max_sub = out->kinematic_score;
    if (out->snr_uniformity_score > max_sub)  max_sub = out->snr_uniformity_score;
    if (out->clock_score > max_sub)           max_sub = out->clock_score;
    if (out->constellation_score > max_sub)   max_sub = out->constellation_score;
    if (out->rf_jam_score > max_sub)          max_sub = out->rf_jam_score;

    /* Count how many independent sensors agree */
    uint8_t active_detectors = 0;
    if (out->rf_disagree_score >= 40)    active_detectors++;
    if (out->kinematic_score >= 40)      active_detectors++;
    if (out->snr_uniformity_score >= 40) active_detectors++;
    if (out->clock_score >= 40)          active_detectors++;
    if (out->constellation_score >= 40)  active_detectors++;
    if (out->rf_jam_score >= 40)         active_detectors++;

    int fused = (int)max_sub + (active_detectors > 1 ? (active_detectors - 1) * 14 : 0);
    out->fused_score = clamp_u8(fused);

    /* Hold CRITICAL/WARNING for 4s after transient teleport tick so user sees it clearly */
    if (out->fused_score >= 75) {
        ctx->spoof_hold_ticks = 4;
    } else if (ctx->spoof_hold_ticks > 0) {
        ctx->spoof_hold_ticks--;
        if (out->fused_score < 60) {
            out->fused_score = 60;
        }
    }

    if (out->fused_score >= 75) {
        out->level = THREAT_CRITICAL;
    } else if (out->fused_score >= 50) {
        out->level = THREAT_WARNING;
    } else if (out->fused_score >= 25) {
        out->level = THREAT_ADVISORY;
    } else {
        out->level = THREAT_NOMINAL;
    }

    /* Human-readable tactical summary */
    if (out->alert_flags == ALERT_NONE) {
        if (!gnss->has_fix) {
            snprintf(out->summary, sizeof(out->summary), "Acquiring GNSS fix (%u SVs, %u RF anchors)",
                     gnss->tracked_with_snr, rf->anchor_count);
        } else {
            snprintf(out->summary, sizeof(out->summary), "Nominal: GNSS corroborated by %u RF anchors",
                     rf->anchor_count);
        }
    } else {
        size_t pos = 0;
        out->summary[0] = '\0';
        const struct { uint32_t bit; const char *label; } labels[] = {
            { ALERT_RF_ANCHOR_SPOOF,   "RF-ANCHOR SPOOF" },
            { ALERT_GPS_FROZEN_REPLAY, "GPS REPLAY/FREEZE" },
            { ALERT_KINEMATIC_JUMP,    "TELEPORT JUMP" },
            { ALERT_UNIFORM_SNR_SPOOF, "UNIFORM-SNR SDR SPOOF" },
            { ALERT_CLOCK_JUMP,        "UTC CLOCK JUMP" },
            { ALERT_CONSTELLATION_DRP, "CONSTELLATION/SNR DROP" },
            { ALERT_RF_24G_JAMMING,    "2.4G RF JAMMING" },
        };
        for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
            if (out->alert_flags & labels[i].bit) {
                pos += (size_t)snprintf(out->summary + pos, sizeof(out->summary) - pos,
                                        "%s%s", pos ? " + " : "", labels[i].label);
            }
        }
    }
}

const char *fusion_level_name(ghostwatch_threat_level_t lvl)
{
    switch (lvl) {
        case THREAT_NOMINAL:  return "NOMINAL";
        case THREAT_ADVISORY: return "ADVISORY";
        case THREAT_WARNING:  return "WARNING";
        case THREAT_CRITICAL: return "CRITICAL";
        default:              return "UNKNOWN";
    }
}
