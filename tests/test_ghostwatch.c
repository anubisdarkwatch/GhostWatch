#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../main/gnss_parser.h"
#include "../main/rf_scanner.h"
#include "../main/fusion_engine.h"
#include "../main/spoof_sim.h"

static void make_static_rf(rf_snapshot_t *rf, int8_t ed_boost)
{
    memset(rf, 0, sizeof(*rf));
    rf->anchor_count = 6;
    rf->wifi_count = 4;
    rf->wifi6_count = 2;
    rf->ieee154_count = 2;
    for (uint8_t i = 0; i < 4; i++) {
        rf->anchors[i].id = 0xAA1122334400ULL + i;
        rf->anchors[i].type = RF_ANCHOR_WIFI_BSSID;
        rf->anchors[i].rssi_dbm = -62 - i * 4;
        rf->anchors[i].channel = 6;
    }
    for (uint8_t i = 0; i < 2; i++) {
        rf->anchors[4 + i].id = 0x1540000012340000ULL + i;
        rf->anchors[4 + i].type = RF_ANCHOR_IEEE154_PAN;
        rf->anchors[4 + i].rssi_dbm = -70;
        rf->anchors[4 + i].channel = 15;
    }
    rf->ed_baseline_ready = true;
    rf->ed_elevated_channels = (ed_boost >= 14) ? 16 : 0;
    rf->ed_mean_delta_db = (float)ed_boost;
    rf->ed_peak_dbm = (int8_t)(-92 + ed_boost);
    for (int i = 0; i < RF_ED_CHANNELS; i++) {
        rf->ed_baseline_dbm[i] = -94.0f;
        rf->ed_dbm[i] = (int8_t)(-94 + ed_boost);
    }
}

int main(void)
{
    fusion_thresholds_t thr = { .anchor_move_m = 180, .max_speed_mps = 65, .jam_delta_db = 14 };
    gnss_state_t gnss;
    fusion_ctx_t ctx;
    rf_snapshot_t rf;
    ghostwatch_report_t rep;

    /* 1. Haversine sanity check (~111.2 km per degree of latitude) */
    double d_lat = fusion_haversine_m(30.0, -97.0, 31.0, -97.0);
    assert(fabs(d_lat - 111195.0) < 500.0);
    printf("[PASS] Haversine accuracy (%.1f m/deg)\n", d_lat);

    /* 2. Normal walk stays NOMINAL */
    gnss_parser_init(&gnss);
    fusion_init(&ctx);
    spoof_sim_set_mode(SIM_MODE_NORMAL_WALK);
    make_static_rf(&rf, 0);
    for (int t = 1; t <= 10; t++) {
        uint64_t now = (uint64_t)t * 1000ULL;
        spoof_sim_step_1hz(&gnss, now);
        gnss_parser_update_stats(&gnss, now);
        fusion_evaluate(&ctx, &gnss, &rf, &thr, now, &rep);
    }
    assert(gnss.has_fix && gnss.tracked_with_snr == 10);
    assert(rep.level == THREAT_NOMINAL && rep.alert_flags == ALERT_NONE);
    printf("[PASS] Normal walk stays NOMINAL (sats=%u snr=%.1f sd=%.2f)\n",
           gnss.tracked_with_snr, gnss.snr_mean, gnss.snr_stddev);

    /* 3. Teleport spoof against stationary RF anchors triggers CRITICAL */
    gnss_parser_init(&gnss);
    fusion_init(&ctx);
    spoof_sim_set_mode(SIM_MODE_TELEPORT_SPOOF);
    make_static_rf(&rf, 0);
    uint32_t seen_flags = 0;
    ghostwatch_threat_level_t max_lvl = THREAT_NOMINAL;
    for (int t = 1; t <= 10; t++) {
        uint64_t now = (uint64_t)t * 1000ULL;
        spoof_sim_step_1hz(&gnss, now);
        gnss_parser_update_stats(&gnss, now);
        fusion_evaluate(&ctx, &gnss, &rf, &thr, now, &rep);
        seen_flags |= rep.alert_flags;
        if (rep.level > max_lvl) max_lvl = rep.level;
    }
    assert(max_lvl == THREAT_CRITICAL);
    assert((seen_flags & ALERT_RF_ANCHOR_SPOOF) != 0);
    assert((seen_flags & ALERT_KINEMATIC_JUMP) != 0);
    assert((seen_flags & ALERT_CLOCK_JUMP) != 0);
    printf("[PASS] Teleport spoof caught: %s (flags=0x%02X disp=%.0fm jacc=%.0f%%)\n",
           fusion_level_name(max_lvl), seen_flags, rep.gps_disp_from_ref_m, rep.rf_jaccard * 100.0f);

    /* 4. Uniform-SNR single-constellation SDR spoof triggers CRITICAL */
    gnss_parser_init(&gnss);
    fusion_init(&ctx);
    spoof_sim_set_mode(SIM_MODE_MEACONING_SNR);
    make_static_rf(&rf, 0);
    seen_flags = 0;
    max_lvl = THREAT_NOMINAL;
    for (int t = 1; t <= 10; t++) {
        uint64_t now = (uint64_t)t * 1000ULL;
        spoof_sim_step_1hz(&gnss, now);
        gnss_parser_update_stats(&gnss, now);
        fusion_evaluate(&ctx, &gnss, &rf, &thr, now, &rep);
        seen_flags |= rep.alert_flags;
        if (rep.level > max_lvl) max_lvl = rep.level;
    }
    assert(max_lvl == THREAT_CRITICAL);
    assert((seen_flags & ALERT_UNIFORM_SNR_SPOOF) != 0);
    assert((seen_flags & ALERT_CONSTELLATION_DRP) != 0);
    printf("[PASS] Uniform-SNR SDR spoof caught: %s (snr_sd=%.2f flags=0x%02X)\n",
           fusion_level_name(max_lvl), gnss.snr_stddev, seen_flags);

    /* 5. Broadband 2.4 GHz + L1 jamming triggers CRITICAL */
    gnss_parser_init(&gnss);
    fusion_init(&ctx);
    spoof_sim_set_mode(SIM_MODE_JAMMING_24G);
    seen_flags = 0;
    max_lvl = THREAT_NOMINAL;
    for (int t = 1; t <= 10; t++) {
        uint64_t now = (uint64_t)t * 1000ULL;
        spoof_sim_step_1hz(&gnss, now);
        gnss_parser_update_stats(&gnss, now);
        make_static_rf(&rf, spoof_sim_ed_noise_boost_db());
        fusion_evaluate(&ctx, &gnss, &rf, &thr, now, &rep);
        seen_flags |= rep.alert_flags;
        if (rep.level > max_lvl) max_lvl = rep.level;
    }
    assert(max_lvl == THREAT_CRITICAL);
    assert((seen_flags & ALERT_RF_24G_JAMMING) != 0);
    assert((seen_flags & ALERT_CONSTELLATION_DRP) != 0);
    printf("[PASS] 2.4 GHz + L1 jamming caught: %s (flags=0x%02X)\n",
           fusion_level_name(max_lvl), seen_flags);

    printf("ALL GHOSTWATCH FUSION UNIT TESTS PASSED!\n");
    return 0;
}
