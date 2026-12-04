#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "board_config.h"
#include "cam_foxhunt.h"
#include "csi_radar.h"
#include "esp_system.h"
#include "flipper_bridge.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_status.h"
#include "rf_scanner.h"
#include "rf_zones.h"
#include "sd_logger.h"
#include "ghostwatch_app.h"

static void print_help(void)
{
    printf("\n=== GhostWatch v3.0 CLI (USB / Flipper UART) ===\n"
           "  status                       Show fused threat status & telemetry\n"
           "  sats                         Show multi-constellation GNSS skyplot table\n"
           "  rf                           Show Wi-Fi 6, 802.15.4 & BLE ambient anchors\n"
           "  ed                           Show 16-ch 2.4 GHz ED noise floor bar graph\n"
           "  drones                       Show ASTM F3411 Drone Remote ID tracks\n"
           "  csi                          Show Wi-Fi 6 CSI passive motion radar status\n"
           "  sentry [on|off|clear]        Arm/disarm CSI Perimeter Tripwire & show breaches\n"
           "  shadow                       Show RF Shadow / tracker detector suspects\n"
           "  cams                         Show covert streaming Wi-Fi camera candidates\n"
           "  fox [next|off|<MAC>]         RSSI Geiger Foxhunt lock onto camera/tracker MAC\n"
           "  zone [save <n>|del <n>|clear] Save/list RF Fingerprint Zones (GPS-free indoor ID)\n"
           "  sim <off|walk|teleport|snr|jam|drone>  Built-in spoof/jam/drone simulator\n"
           "  led <stealth|normal|bright>  Set 3x RGB LED threat gauge mode\n"
           "  ledtest <gpio>               Live-test RGB LEDs on a GPIO (skips USB 12/13)\n"
           "  ap <on|off>                  Toggle Web UI SoftAP (192.168.4.1)\n"
           "  stream <on|off>              1 Hz compact telemetry stream (Flipper screen)\n"
           "  rebaseline                   Reset RF-anchor checkpoint\n"
           "  log                          Show recent recorded threat alerts\n"
           "  pinout                       Show current GPIO mapping\n"
           "  setpin <key> <val>           Remap pin (gps_rx,gps_tx,gps_baud,led,sd_cs,sd_clk,sd_mosi,sd_miso)\n"
           "  save / resetpins / reboot    Persist NVS config or reboot\n\n");
}

static ghostwatch_telemetry_t *cli_get_telemetry_alloc(void)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        printf("Out of memory.\n");
        return NULL;
    }
    ghostwatch_get_telemetry(t);
    return t;
}

static void print_status(void)
{
    ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
    if (!t) return;

    printf("\n[GHOSTWATCH] Level=%s Score=%u/100 Sim=%s SD=%s AP=%s\n",
           fusion_level_name(t->report.level), t->report.fused_score,
           spoof_sim_mode_name(t->sim_mode),
           sd_logger_is_mounted() ? sd_logger_session_path() : "RAM-ONLY",
           rf_scanner_is_softap_enabled() ? "ON(192.168.4.1)" : "OFF");
    printf("  Summary : %s\n", t->report.summary);
    printf("  GNSS    : fix=%s lat=%.6f lon=%.6f alt=%.1fm spd=%.1fm/s sats=%u(GPS:%u GLO:%u BDS:%u GAL:%u)\n",
           t->gnss.has_fix ? "YES" : "NO", t->gnss.lat_deg, t->gnss.lon_deg, t->gnss.alt_m, t->gnss.speed_mps,
           t->gnss.tracked_with_snr, t->gnss.gps_tracked, t->gnss.glonass_tracked,
           t->gnss.beidou_tracked, t->gnss.galileo_tracked);
    printf("  Sky SNR : mean=%.1f dB-Hz stddev=%.2f lowEl=%.1f(%u) highEl=%.1f(%u)\n",
           t->gnss.snr_mean, t->gnss.snr_stddev,
           t->gnss.low_elev_snr_mean, t->gnss.low_elev_count,
           t->gnss.high_elev_snr_mean, t->gnss.high_elev_count);
    printf("  RF      : wifi=%u(he=%u) i154=%u jaccard=%.0f%%(%u/%u) disp=%.0fm edPeak=%ddBm edDelta=+%.1fdB(%u/16)\n",
           t->rf.wifi_count, t->rf.wifi6_count, t->rf.ieee154_count,
           t->report.rf_jaccard * 100.0f, t->report.rf_shared_anchors, t->report.rf_ref_anchors,
           t->report.gps_disp_from_ref_m, t->rf.ed_peak_dbm, t->rf.ed_mean_delta_db,
           t->rf.ed_elevated_channels);
    printf("  Scores  : rf_anchor=%u kin=%u snr_unif=%u clk=%u const=%u jam24=%u\n",
           t->report.rf_disagree_score, t->report.kinematic_score, t->report.snr_uniformity_score,
           t->report.clock_score, t->report.constellation_score, t->report.rf_jam_score);
    free(t);
}

static void print_sats(void)
{
    ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
    if (!t) return;
    printf("\nCONST PRN  ELV  AZM  SNR  USE\n");
    for (uint8_t i = 0; i < t->gnss.sat_count; i++) {
        const gnss_sat_t *s = &t->gnss.sats[i];
        printf(" %-3s  %3u  %3d  %3u  %3d   %c\n",
               gnss_const_name(s->constellation), s->prn,
               s->elevation_deg, s->azimuth_deg, s->snr_dbhz,
               s->in_use ? '*' : ' ');
    }
    printf("Total: %u SVs (%u with SNR, NMEA ok=%lu bad=%lu)\n",
           t->gnss.sat_count, t->gnss.tracked_with_snr,
           (unsigned long)t->gnss.sentences_ok, (unsigned long)t->gnss.sentences_bad_csum);
    free(t);
}

static void print_rf(void)
{
    ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
    if (!t) return;
    printf("\nTYPE   ID                 CH  RSSI  FLAGS\n");
    for (uint8_t i = 0; i < t->rf.anchor_count; i++) {
        const rf_anchor_t *a = &t->rf.anchors[i];
        if (a->type == RF_ANCHOR_WIFI_BSSID) {
            printf("WIFI   %02X:%02X:%02X:%02X:%02X:%02X  %2u  %4d  %s\n",
                   (unsigned)((a->id >> 40) & 0xFF), (unsigned)((a->id >> 32) & 0xFF),
                   (unsigned)((a->id >> 24) & 0xFF), (unsigned)((a->id >> 16) & 0xFF),
                   (unsigned)((a->id >> 8) & 0xFF),  (unsigned)(a->id & 0xFF),
                   a->channel, a->rssi_dbm, a->is_wifi6_he ? "WiFi6-HE" : "");
        } else {
            uint16_t pan = (uint16_t)((a->id >> 16) & 0xFFFF);
            uint16_t src = (uint16_t)(a->id & 0xFFFF);
            printf("15.4   PAN:0x%04X/%04X    %2u  %4d  Zigbee/Thread\n",
                   pan, src, a->channel, a->rssi_dbm);
        }
    }
    printf("Total: %u anchors (Wi-Fi=%u, Wi-Fi6=%u, 802.15.4=%u)\n",
           t->rf.anchor_count, t->rf.wifi_count, t->rf.wifi6_count, t->rf.ieee154_count);
    free(t);
}

static void print_ed(void)
{
    ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
    if (!t) return;
    printf("\n2.4 GHz IEEE 802.15.4 ED Spectrum (sweeps=%lu baseline=%s)\n",
           (unsigned long)t->rf.ed_sweeps, t->rf.ed_baseline_ready ? "LOCKED" : "WARMUP");
    for (int i = 0; i < RF_ED_CHANNELS; i++) {
        int ch = 11 + i;
        int freq = 2405 + i * 5;
        int dbm = t->rf.ed_dbm[i];
        int base = (int)t->rf.ed_baseline_dbm[i];
        int bars = (dbm + 100) / 2;
        if (bars < 0) bars = 0;
        if (bars > 35) bars = 35;
        printf("Ch%2d (%dMHz) %4ddBm (base %4d) |", ch, freq, dbm, base);
        for (int b = 0; b < bars; b++) putchar('#');
        putchar('\n');
    }
    free(t);
}

static void print_pinout(void)
{
    const ghostwatch_config_t *c = board_config_get();
    printf("\n=== Active Pinout (save + reboot to apply hardware pin changes) ===\n"
           "  gps_rx        = GPIO %d  (connect to Rabbit-Labs GPS TX)\n"
           "  gps_tx        = GPIO %d  (connect to Rabbit-Labs GPS RX)\n"
           "  gps_baud      = %ld\n"
           "  led           = GPIO %d  (count=%u, mode=%u)\n"
           "  sd_cs         = GPIO %d\n"
           "  sd_clk        = GPIO %d\n"
           "  sd_mosi       = GPIO %d\n"
           "  sd_miso       = GPIO %d\n"
           "  anchor_move_m = %u m | max_speed_mps = %u m/s | jam_delta_db = %u dB\n",
           c->gps_rx_pin, c->gps_tx_pin, (long)c->gps_baud,
           c->led_pin, c->led_count, c->led_mode,
           c->sd_cs_pin, c->sd_clk_pin, c->sd_mosi_pin, c->sd_miso_pin,
           c->anchor_move_m, c->max_speed_mps, c->jam_delta_db);
}

static void process_line(char *line)
{
    /* Companion protocol over USB-C (e.g. Cardputer Zero): CMD:* */
    while (*line == ' ' || *line == '\t') line++;
    if (strncasecmp(line, "CMD:", 4) == 0) {
        if (strncasecmp(line, "CMD:BRIDGE:OFF", 14) != 0) {
            flipper_bridge_set_usb_stream(true);
        }
        flipper_bridge_handle_cmd(line);
        return;
    }

    char *cmd = strtok(line, " \t\r\n");
    if (!cmd) return;

    if (strcasecmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        print_help();
    } else if (strcasecmp(cmd, "status") == 0) {
        print_status();
    } else if (strcasecmp(cmd, "sats") == 0) {
        print_sats();
    } else if (strcasecmp(cmd, "rf") == 0) {
        print_rf();
    } else if (strcasecmp(cmd, "ed") == 0) {
        print_ed();
    } else if (strcasecmp(cmd, "pinout") == 0) {
        print_pinout();
    } else if (strcasecmp(cmd, "rebaseline") == 0) {
        ghostwatch_reset_baseline();
        printf("RF-anchor & sky baseline reset.\n");
    } else if (strcasecmp(cmd, "save") == 0) {
        esp_err_t e = board_config_save();
        printf("Config save: %s\n", esp_err_to_name(e));
    } else if (strcasecmp(cmd, "resetpins") == 0) {
        board_config_reset_defaults();
        printf("Reset to Kconfig defaults & saved. Run 'reboot' to apply.\n");
    } else if (strcasecmp(cmd, "reboot") == 0) {
        printf("Rebooting GhostWatch...\n");
        vTaskDelay(pdMS_TO_TICKS(150));
        esp_restart();
    } else if (strcasecmp(cmd, "sim") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (!arg) {
            printf("Current sim: %s\n", spoof_sim_mode_name(spoof_sim_get_mode()));
        } else if (strcasecmp(arg, "off") == 0)      { ghostwatch_set_sim_mode(SIM_MODE_OFF);            printf("Sim OFF (live GPS).\n"); }
        else if (strcasecmp(arg, "walk") == 0)       { ghostwatch_set_sim_mode(SIM_MODE_NORMAL_WALK);    printf("Sim: NORMAL WALK.\n"); }
        else if (strcasecmp(arg, "teleport") == 0)   { ghostwatch_set_sim_mode(SIM_MODE_TELEPORT_SPOOF); printf("Sim: TELEPORT SPOOF.\n"); }
        else if (strcasecmp(arg, "snr") == 0)        { ghostwatch_set_sim_mode(SIM_MODE_MEACONING_SNR);  printf("Sim: UNIFORM-SNR SDR SPOOF.\n"); }
        else if (strcasecmp(arg, "jam") == 0)        { ghostwatch_set_sim_mode(SIM_MODE_JAMMING_24G);    printf("Sim: 2.4G + L1 JAMMING.\n"); }
        else if (strcasecmp(arg, "drone") == 0)      { ghostwatch_set_sim_mode(SIM_MODE_DRONE_DEMO);     printf("Sim: DRONE REMOTE ID DEMO.\n"); }
        else printf("Usage: sim <off|walk|teleport|snr|jam|drone>\n");
    } else if (strcasecmp(cmd, "drones") == 0) {
        ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
        if (!t) return;
        printf("\nDrone Remote ID Tracks (%u):\n", t->drones.count);
        for (uint8_t i = 0; i < t->drones.count; i++) {
            const drone_track_t *d = &t->drones.tracks[i];
            printf("  %s (%s) dist=%.0fm brg=%.0f agl=%.0fm spd=%.1fm/s rssi=%d (%.5f,%.5f)\n",
                   d->uas_id, drone_ua_type_name(d->ua_type), d->dist_m, d->bearing_deg,
                   d->height_agl_m, d->speed_mps, d->rssi_dbm, d->lat_deg, d->lon_deg);
        }
        free(t);
    } else if (strcasecmp(cmd, "csi") == 0) {
        ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
        if (!t) return;
        printf("\nWi-Fi 6 CSI Radar: en=%s locked=%s target=%02X:%02X:%02X:%02X:%02X:%02X (%ddBm) motion=%u/100 thresh=%u alert=%s frames=%lu\n",
               t->csi.enabled ? "YES" : "NO", t->csi.locked ? "YES" : "NO",
               t->csi.target_mac[0], t->csi.target_mac[1], t->csi.target_mac[2],
               t->csi.target_mac[3], t->csi.target_mac[4], t->csi.target_mac[5],
               t->csi.target_rssi, t->csi.motion_score, t->csi.tripwire_thresh,
               t->csi.motion_alert ? "MOTION!" : "quiet", (unsigned long)t->csi.frames_rx);
        free(t);
    } else if (strcasecmp(cmd, "shadow") == 0) {
        ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
        if (!t) return;
        printf("\nRF Shadow Detector (cell=%u suspects=%u trackers=%u total=%u):\n",
               t->shadows.current_cell_id, t->shadows.suspect_count,
               t->shadows.tracker_count, t->shadows.count);
        for (uint8_t i = 0; i < t->shadows.count && i < 16; i++) {
            const shadow_device_t *s = &t->shadows.devices[i];
            printf("  %-13s %02X:%02X:%02X:%02X:%02X:%02X sc=%3u cells=%u span=%.0fm rssi=%d seen=%lu\n",
                   shadow_kind_name(s->kind),
                   s->last_mac[0], s->last_mac[1], s->last_mac[2],
                   s->last_mac[3], s->last_mac[4], s->last_mac[5],
                   s->suspicion_score, s->distinct_cells, s->max_span_m,
                   s->rssi_dbm, (unsigned long)s->seen_count);
        }
        free(t);
    } else if (strcasecmp(cmd, "sentry") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (arg && strcasecmp(arg, "on") == 0) {
            csi_radar_set_sentry(true);
            printf("CSI Perimeter Tripwire Sentry ARMING (5s grace period)...\n");
        } else if (arg && strcasecmp(arg, "off") == 0) {
            csi_radar_set_sentry(false);
            printf("CSI Perimeter Tripwire Sentry DISARMED.\n");
        } else if (arg && strcasecmp(arg, "clear") == 0) {
            csi_radar_clear_breaches();
            printf("CSI Sentry breach log cleared.\n");
        } else {
            ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
            if (!t) return;
            printf("\nCSI Sentry: %s (arming=%us breaches=%u thresh=%u)\n",
                   t->csi.sentry_armed ? (t->csi.sentry_breach_active ? "BREACH!" : "ARMED") : "DISARMED",
                   t->csi.sentry_arming_s, t->csi.breach_count, t->csi.tripwire_thresh);
            for (uint8_t i = 0; i < t->csi.breach_log_count; i++) {
                printf("  #%u at up=%lus peak=%u/100\n",
                       i + 1, (unsigned long)t->csi.breaches[i].uptime_s,
                       t->csi.breaches[i].peak_score);
            }
            free(t);
        }
    } else if (strcasecmp(cmd, "cams") == 0) {
        ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
        if (!t) return;
        printf("\nStreaming Camera / Covert Emitter Candidates (suspects=%u total=%u):\n",
               t->camfox.suspect_count, t->camfox.count);
        for (uint8_t i = 0; i < t->camfox.count; i++) {
            const cam_candidate_t *c = &t->camfox.cams[i];
            printf("  %02X:%02X:%02X:%02X:%02X:%02X %-9s sc=%3u ch=%2u rssi=%4d pps=%3u kbps=%3u steady=%us%s\n",
                   c->mac[0], c->mac[1], c->mac[2], c->mac[3], c->mac[4], c->mac[5],
                   c->vendor, c->cam_score, c->channel, c->rssi_dbm,
                   c->last_pps, c->last_kbps, c->steady_secs,
                   c->hidden_ssid ? " HIDDEN" : "");
        }
        free(t);
    } else if (strcasecmp(cmd, "fox") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (!arg) {
            ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
            if (!t) return;
            if (t->camfox.fox.active) {
                const foxhunt_state_t *f = &t->camfox.fox;
                printf("Foxhunt: %s %02X:%02X:%02X:%02X:%02X:%02X rssi=%ddBm peak=%ddBm pps=%u\n",
                       f->label, f->target_mac[0], f->target_mac[1], f->target_mac[2],
                       f->target_mac[3], f->target_mac[4], f->target_mac[5],
                       f->rssi_dbm, f->peak_rssi_dbm, f->pps);
            } else {
                printf("Foxhunt OFF. Use 'fox next' or 'fox AA:BB:CC:DD:EE:FF'.\n");
            }
            free(t);
        } else if (strcasecmp(arg, "off") == 0) {
            cam_foxhunt_stop();
            printf("Foxhunt stopped.\n");
        } else if (strcasecmp(arg, "next") == 0) {
            cam_foxhunt_cycle_target();
            printf("Foxhunt cycled to next target.\n");
        } else {
            unsigned int b[6];
            if (sscanf(arg, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
                uint8_t mac[6] = {(uint8_t)b[0], (uint8_t)b[1], (uint8_t)b[2], (uint8_t)b[3], (uint8_t)b[4], (uint8_t)b[5]};
                cam_foxhunt_set_target(mac, "MANUAL");
                printf("Foxhunt locked onto %s.\n", arg);
            } else {
                printf("Usage: fox [next|off|AA:BB:CC:DD:EE:FF]\n");
            }
        }
    } else if (strcasecmp(cmd, "zone") == 0) {
        char *sub = strtok(NULL, " \t\r\n");
        if (!sub || strcasecmp(sub, "list") == 0) {
            ghostwatch_telemetry_t *t = cli_get_telemetry_alloc();
            if (!t) return;
            printf("\nRF Fingerprint Zones (%u saved) | Active: %s (%u%%)%s\n",
                   t->zones.zone_count,
                   t->zones.matched ? t->zones.matched_name : "NONE",
                   t->zones.match_pct,
                   t->zones.gps_conflict ? " [GPS SPOOF CONFLICT!]" : "");
            for (uint8_t i = 0; i < t->zones.zone_count; i++) {
                printf("  %-15s match=%3u%%\n", t->zones.names[i], t->zones.scores[i]);
            }
            free(t);
        } else if (strcasecmp(sub, "save") == 0) {
            char *nm = strtok(NULL, " \t\r\n");
            esp_err_t e = ghostwatch_save_rf_zone(nm);
            printf("Zone save '%s': %s\n", nm ? nm : "AUTO", esp_err_to_name(e));
        } else if (strcasecmp(sub, "del") == 0) {
            char *nm = strtok(NULL, " \t\r\n");
            esp_err_t e = nm ? rf_zones_delete(nm) : ESP_ERR_INVALID_ARG;
            printf("Zone delete: %s\n", esp_err_to_name(e));
        } else if (strcasecmp(sub, "clear") == 0) {
            esp_err_t e = rf_zones_clear_all();
            printf("All RF zones cleared: %s\n", esp_err_to_name(e));
        } else {
            printf("Usage: zone [list|save <name>|del <name>|clear]\n");
        }
    } else if (strcasecmp(cmd, "led") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (arg && strcasecmp(arg, "stealth") == 0)     { board_config_get_mut()->led_mode = LED_MODE_STEALTH; led_status_set_mode(LED_MODE_STEALTH); printf("LED: stealth\n"); }
        else if (arg && strcasecmp(arg, "normal") == 0) { board_config_get_mut()->led_mode = LED_MODE_NORMAL;  led_status_set_mode(LED_MODE_NORMAL);  printf("LED: normal\n"); }
        else if (arg && strcasecmp(arg, "bright") == 0) { board_config_get_mut()->led_mode = LED_MODE_BRIGHT;  led_status_set_mode(LED_MODE_BRIGHT);  printf("LED: bright\n"); }
        else printf("Usage: led <stealth|normal|bright>\n");
    } else if (strcasecmp(cmd, "ledtest") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (!arg) {
            printf("Usage: ledtest <gpio>  (e.g. ledtest 8)\n");
        } else {
            int p = atoi(arg);
            esp_err_t e = led_status_test_pin((int8_t)p);
            printf("LED test on GPIO%d: %s (if LEDs lit R/G/B, run 'setpin led %d' then 'save')\n",
                   p, esp_err_to_name(e), p);
        }
    } else if (strcasecmp(cmd, "ap") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (arg && strcasecmp(arg, "on") == 0)       { rf_scanner_set_softap(true);  printf("SoftAP ON (192.168.4.1)\n"); }
        else if (arg && strcasecmp(arg, "off") == 0) { rf_scanner_set_softap(false); printf("SoftAP OFF (stealth scan)\n"); }
        else printf("Usage: ap <on|off>\n");
    } else if (strcasecmp(cmd, "stream") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (arg && strcasecmp(arg, "on") == 0)       { ghostwatch_set_stream(true);  printf("Stream ON\n"); }
        else if (arg && strcasecmp(arg, "off") == 0) { ghostwatch_set_stream(false); printf("Stream OFF\n"); }
        else printf("Stream is %s\n", ghostwatch_get_stream() ? "ON" : "OFF");
    } else if (strcasecmp(cmd, "bridge") == 0) {
        char *arg = strtok(NULL, " \t\r\n");
        if (arg && strcasecmp(arg, "on") == 0)       { flipper_bridge_set_usb_stream(true);  printf("USB bridge ON\n"); }
        else if (arg && strcasecmp(arg, "off") == 0) { flipper_bridge_set_usb_stream(false); printf("USB bridge OFF\n"); }
        else printf("USB bridge is %s\n", flipper_bridge_get_usb_stream() ? "ON" : "OFF");
    } else if (strcasecmp(cmd, "setpin") == 0) {
        char *k = strtok(NULL, " \t\r\n");
        char *v = strtok(NULL, " \t\r\n");
        if (k && v && board_config_set_by_name(k, atoi(v))) {
            printf("Updated %s = %d (run 'save' then 'reboot' to apply)\n", k, atoi(v));
        } else {
            printf("Invalid key or GPIO (ESP32-C6 valid: -1 or 0..23). Run 'pinout'.\n");
        }
    } else if (strcasecmp(cmd, "log") == 0) {
        ghostwatch_log_entry_t *entries = (ghostwatch_log_entry_t *)malloc(16 * sizeof(*entries));
        if (!entries) {
            printf("Out of memory.\n");
            return;
        }
        size_t n = sd_logger_get_recent_alerts(entries, 16);
        printf("\nRecent Alerts (%u):\n", (unsigned)n);
        for (size_t i = 0; i < n; i++) {
            printf("  [%lus] %-8s sc=%u jacc=%.0f%% ed=+%.1fdB | %s\n",
                   (unsigned long)entries[i].uptime_s,
                   fusion_level_name((ghostwatch_threat_level_t)entries[i].level),
                   entries[i].score, entries[i].rf_jaccard * 100.0f,
                   entries[i].ed_delta_db, entries[i].summary);
        }
        free(entries);
    } else {
        printf("Unknown command '%s'. Type 'help'.\n", cmd);
    }
}

static void cli_task(void *arg)
{
    (void)arg;
    char line[128];
    size_t pos = 0;

    vTaskDelay(pdMS_TO_TICKS(800));
    printf("\nGhostWatch ready. Type 'help' for commands.\n> ");
    fflush(stdout);

    while (1) {
        int ch = getchar();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (pos > 0) {
                line[pos] = '\0';
                if (!flipper_bridge_get_usb_stream()) {
                    putchar('\n');
                }
                process_line(line);
                pos = 0;
            }
            if (!flipper_bridge_get_usb_stream()) {
                printf("> ");
                fflush(stdout);
            }
        } else if ((ch == '\b' || ch == 127) && pos > 0) {
            pos--;
            if (!flipper_bridge_get_usb_stream()) {
                printf("\b \b");
                fflush(stdout);
            }
        } else if (ch >= 32 && ch < 127 && pos < sizeof(line) - 1) {
            line[pos++] = (char)ch;
            if (!flipper_bridge_get_usb_stream()) {
                putchar(ch);
                fflush(stdout);
            }
        }
    }
}

esp_err_t cli_init(void)
{
    xTaskCreate(cli_task, "cli", 4096, NULL, 3, NULL);
    return ESP_OK;
}
