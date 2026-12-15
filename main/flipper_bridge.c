#include "flipper_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include "board_config.h"
#include "cam_foxhunt.h"
#include "csi_radar.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_status.h"
#include "rf_scanner.h"
#include "rf_zones.h"

static const char *TAG = "flip_uart";
static bool s_ready = false;
static volatile bool s_usb_stream = false;

void flipper_bridge_set_usb_stream(bool on)
{
    s_usb_stream = on;
}

bool flipper_bridge_get_usb_stream(void)
{
    return s_usb_stream;
}

static void bridge_emit(const char *buf, size_t len)
{
    if (!buf || len == 0) return;
    if (s_ready) {
        uart_write_bytes(UART_NUM_0, buf, len);
    }
    if (s_usb_stream) {
        fwrite(buf, 1, len, stdout);
        fflush(stdout);
    }
}

static bool parse_mac_str(const char *s, uint8_t out[6])
{
    unsigned int b[6];
    if (!s || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
                     &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

void flipper_bridge_handle_cmd(char *line)
{
    /* Trim CR/LF */
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' || line[len - 1] == ' ')) {
        line[--len] = '\0';
    }
    if (len < 4) return;

    if (strcasecmp(line, "CMD:BRIDGE:ON") == 0) {
        s_usb_stream = true;
        return;
    }
    if (strcasecmp(line, "CMD:BRIDGE:OFF") == 0) {
        s_usb_stream = false;
        return;
    }

    if (!s_usb_stream) {
        ESP_LOGI(TAG, "Companion RX: %s", line);
    }

    if (strncasecmp(line, "CMD:SIM:", 8) == 0) {
        const char *v = line + 8;
        if (strcasecmp(v, "off") == 0)           ghostwatch_set_sim_mode(SIM_MODE_OFF);
        else if (strcasecmp(v, "walk") == 0)     ghostwatch_set_sim_mode(SIM_MODE_NORMAL_WALK);
        else if (strcasecmp(v, "teleport") == 0) ghostwatch_set_sim_mode(SIM_MODE_TELEPORT_SPOOF);
        else if (strcasecmp(v, "snr") == 0)      ghostwatch_set_sim_mode(SIM_MODE_MEACONING_SNR);
        else if (strcasecmp(v, "jam") == 0)      ghostwatch_set_sim_mode(SIM_MODE_JAMMING_24G);
        else if (strcasecmp(v, "drone") == 0)    ghostwatch_set_sim_mode(SIM_MODE_DRONE_DEMO);
    } else if (strncasecmp(line, "CMD:AP:", 7) == 0) {
        const char *v = line + 7;
        rf_scanner_set_softap(strcasecmp(v, "on") == 0);
    } else if (strncasecmp(line, "CMD:LED:", 8) == 0) {
        const char *v = line + 8;
        ghostwatch_led_mode_t m = LED_MODE_NORMAL;
        if (strcasecmp(v, "stealth") == 0) m = LED_MODE_STEALTH;
        else if (strcasecmp(v, "bright") == 0) m = LED_MODE_BRIGHT;
        board_config_get_mut()->led_mode = (uint8_t)m;
        led_status_set_mode(m);
    } else if (strcasecmp(line, "CMD:REBASE") == 0) {
        ghostwatch_reset_baseline();
    } else if (strcasecmp(line, "CMD:CSI_RECAL") == 0) {
        csi_radar_recalibrate();
    } else if (strcasecmp(line, "CMD:SENTRY:TOGGLE") == 0) {
        csi_radar_toggle_sentry();
    } else if (strcasecmp(line, "CMD:SENTRY:ON") == 0) {
        csi_radar_set_sentry(true);
    } else if (strcasecmp(line, "CMD:SENTRY:OFF") == 0) {
        csi_radar_set_sentry(false);
    } else if (strcasecmp(line, "CMD:SENTRY:CLEAR") == 0) {
        csi_radar_clear_breaches();
    } else if (strcasecmp(line, "CMD:ZONE:SAVE") == 0) {
        ghostwatch_save_rf_zone(NULL);
    } else if (strncasecmp(line, "CMD:ZONE:SAVE:", 14) == 0) {
        ghostwatch_save_rf_zone(line + 14);
    } else if (strcasecmp(line, "CMD:FOX:NEXT") == 0) {
        cam_foxhunt_cycle_target();
    } else if (strcasecmp(line, "CMD:FOX:OFF") == 0) {
        cam_foxhunt_stop();
    } else if (strncasecmp(line, "CMD:TIME:", 9) == 0) {
        long long ep = strtoll(line + 9, NULL, 10);
        if (ep > 1700000000LL) {
            struct timeval tv = { .tv_sec = (time_t)ep, .tv_usec = 0 };
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "UTC clock synced via companion/flasher: %lld", ep);
        }
    } else if (strncasecmp(line, "CMD:FOX:MAC:", 12) == 0) {
        uint8_t mac[6];
        if (parse_mac_str(line + 12, mac)) {
            cam_foxhunt_set_target(mac, "LOCKED");
        }
    }
}

static void flipper_rx_task(void *arg)
{
    (void)arg;
    uint8_t rx[64];
    char line[96];
    size_t pos = 0;

    while (1) {
        int n = uart_read_bytes(UART_NUM_0, rx, sizeof(rx), pdMS_TO_TICKS(100));
        if (n <= 0) continue;
        for (int i = 0; i < n; i++) {
            char c = (char)rx[i];
            if (c == '\n' || c == '\r') {
                if (pos > 0) {
                    line[pos] = '\0';
                    flipper_bridge_handle_cmd(line);
                    pos = 0;
                }
            } else if (pos < sizeof(line) - 1 && c >= 32 && c < 127) {
                line[pos++] = c;
            }
        }
    }
}

esp_err_t flipper_bridge_init(void)
{
    uart_config_t ucfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_driver_install(UART_NUM_0, 1024, 512, 0, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "UART0 install failed (%s); Flipper bridge disabled", esp_err_to_name(err));
        return err;
    }
    uart_param_config(UART_NUM_0, &ucfg);
    /* Default ESP32-C6 UART0 pins: GPIO16 (TX) & GPIO17 (RX) -> Flipper Zero Pins 13/14 */
    uart_set_pin(UART_NUM_0, 16, 17, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);

    s_ready = true;
    xTaskCreate(flipper_rx_task, "flip_rx", 3072, NULL, 4, NULL);
    ESP_LOGI(TAG, "Flipper Zero UART0 bridge active on GPIO16/17 @ 115200");
    return ESP_OK;
}

void flipper_bridge_publish(const ghostwatch_telemetry_t *t)
{
    if ((!s_ready && !s_usb_stream) || !t) return;

    const char *drone_id = (t->drones.count > 0) ? t->drones.tracks[0].uas_id : "-";
    int drone_dist = (t->drones.count > 0 && t->drones.tracks[0].dist_m >= 0)
                   ? (int)t->drones.tracks[0].dist_m : -1;

    const ghostwatch_config_t *cfg = board_config_get();
    const char *led_s = (cfg->led_mode == LED_MODE_STEALTH) ? "stealth"
                      : (cfg->led_mode == LED_MODE_BRIGHT)  ? "bright" : "normal";

    char frame[256];
    int n = snprintf(frame, sizeof(frame),
        "$SS,%u,%u,%02lX,%u,%d,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%s,%u,%s,%s,%d,%s\n",
        (unsigned)t->report.level,
        (unsigned)t->report.fused_score,
        (unsigned long)t->report.alert_flags,
        (unsigned)t->gnss.tracked_with_snr,
        (int)(t->gnss.snr_mean * 10.0f),
        (unsigned)t->rf.wifi_count,
        (unsigned)t->rf.ieee154_count,
        (unsigned)t->rf.ble_count,
        (unsigned)t->drones.count,
        (unsigned)t->shadows.suspect_count,
        (unsigned)t->csi.motion_score,
        t->csi.motion_alert ? 1U : 0U,
        (unsigned)(t->report.rf_jaccard * 100.0f),
        (int)t->report.gps_disp_from_ref_m,
        (int)(t->rf.ed_mean_delta_db * 10.0f),
        spoof_sim_mode_name(t->sim_mode),
        rf_scanner_is_softap_enabled() ? 1U : 0U,
        led_s,
        drone_id,
        drone_dist,
        t->report.summary);

    if (n > 0) {
        bridge_emit(frame, (size_t)n);
    }

    /* 2. Live 16-channel 2.4 GHz ED Spectrum ($ED) + baseline ($EB) */
    int pos = snprintf(frame, sizeof(frame), "$ED");
    for (int i = 0; i < RF_ED_CHANNELS && pos < (int)sizeof(frame) - 8; i++) {
        pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos, ",%d", (int)t->rf.ed_dbm[i]);
    }
    pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos, "\n");
    bridge_emit(frame, (size_t)pos);

    pos = snprintf(frame, sizeof(frame), "$EB");
    for (int i = 0; i < RF_ED_CHANNELS && pos < (int)sizeof(frame) - 8; i++) {
        pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos, ",%d", (int)t->rf.ed_baseline_dbm[i]);
    }
    pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos, "\n");
    bridge_emit(frame, (size_t)pos);

    /* 3. Top 10 visible satellites for Flipper Mini Polar Skyplot ($SK) */
    uint8_t vis = 0;
    for (uint8_t i = 0; i < t->gnss.sat_count && vis < 10; i++) {
        if (t->gnss.sats[i].elevation_deg >= 0) vis++;
    }
    pos = snprintf(frame, sizeof(frame), "$SK,%u", (unsigned)vis);
    uint8_t emitted = 0;
    for (uint8_t i = 0; i < t->gnss.sat_count && emitted < 10 && pos < (int)sizeof(frame) - 24; i++) {
        const gnss_sat_t *s = &t->gnss.sats[i];
        if (s->elevation_deg < 0) continue;
        char ct = (s->constellation == GNSS_CONST_GPS)     ? 'G'
                : (s->constellation == GNSS_CONST_GLONASS) ? 'R'
                : (s->constellation == GNSS_CONST_BEIDOU)  ? 'B'
                : (s->constellation == GNSS_CONST_GALILEO) ? 'E' : '?';
        pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos,
                        ",%c:%u:%d:%u:%d", ct, (unsigned)s->prn,
                        (int)s->elevation_deg, (unsigned)s->azimuth_deg, (int)s->snr_dbhz);
        emitted++;
    }
    pos += snprintf(frame + pos, sizeof(frame) - (size_t)pos, "\n");
    bridge_emit(frame, (size_t)pos);

    /* 4. v3.0 Extension frame ($EX): RF Zones, CSI Sentry, Hidden Cams, Foxhunt Geiger */
    uint8_t sentry_st = 0;
    if (t->csi.sentry_armed) {
        if (t->csi.sentry_arming_s > 0) sentry_st = t->csi.sentry_arming_s; /* 1..5 */
        else if (t->csi.sentry_breach_active) sentry_st = 11;              /* BREACH */
        else sentry_st = 10;                                               /* ARMED */
    }

    char fox_mac[20] = "-";
    const foxhunt_state_t *fx = &t->camfox.fox;
    if (fx->active) {
        snprintf(fox_mac, sizeof(fox_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                 fx->target_mac[0], fx->target_mac[1], fx->target_mac[2],
                 fx->target_mac[3], fx->target_mac[4], fx->target_mac[5]);
    }
    const char *zname = t->zones.matched ? t->zones.matched_name : "-";
    const char *flbl  = (fx->active && fx->label[0]) ? fx->label : "-";

    pos = snprintf(frame, sizeof(frame),
        "$EX,%s,%u,%u,%u,%u,%u,%u,%u,%d,%d,%u,%s,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u:%u:%u:%u\n",
        zname,
        (unsigned)t->zones.match_pct,
        t->zones.gps_conflict ? 1U : 0U,
        (unsigned)sentry_st,
        (unsigned)t->csi.breach_count,
        (unsigned)t->camfox.suspect_count,
        (unsigned)t->camfox.top_cam_score,
        fx->active ? 1U : 0U,
        (int)fx->rssi_dbm,
        (int)fx->peak_rssi_dbm,
        (unsigned)fx->pps,
        flbl,
        fox_mac,
        (unsigned)t->zones.zone_count,
        (unsigned)t->csi.state,
        (unsigned)t->csi.cal_pct,
        (unsigned)t->csi.reliability,
        t->csi.presence ? 1U : 0U,
        (unsigned)t->csi.target_count,
        (unsigned)t->csi.amp_score,
        (unsigned)t->csi.phase_score,
        (unsigned)t->csi.corr_score,
        (unsigned)t->csi.path_score[0],
        (unsigned)t->csi.path_score[1],
        (unsigned)t->csi.path_score[2],
        (unsigned)t->csi.path_score[3]);
    if (pos > 0) {
        bridge_emit(frame, (size_t)pos);
    }
}

void flipper_bridge_publish_fox_fast(uint64_t now_ms)
{
    if (!s_ready && !s_usb_stream) return;
    foxhunt_state_t fx;
    cam_foxhunt_get_fox(&fx, now_ms);
    if (!fx.active) return;

    char frame[96];
    int n = snprintf(frame, sizeof(frame),
        "$FX,1,%d,%d,%u,%lu,%s,%02X:%02X:%02X:%02X:%02X:%02X\n",
        (int)fx.rssi_dbm,
        (int)fx.peak_rssi_dbm,
        (unsigned)fx.pps,
        (unsigned long)fx.age_ms,
        fx.label[0] ? fx.label : "TARGET",
        fx.target_mac[0], fx.target_mac[1], fx.target_mac[2],
        fx.target_mac[3], fx.target_mac[4], fx.target_mac[5]);
    if (n > 0) {
        bridge_emit(frame, (size_t)n);
    }
}
