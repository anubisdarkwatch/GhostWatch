#include "adv_standalone.h"
#include "adv_csi.h"
#include "adv_opsec.h"
#include "adv_vault.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "adv_sa";

static const char *s_sim_modes[6] = {"off", "walk", "teleport", "snr", "jam", "drone"};
static int s_sim_idx = 0;
static uint32_t s_sim_tick = 0;

/* Camera OUI lookup table (3-byte prefix) */
typedef struct {
    uint8_t oui[3];
    const char *vendor;
} cam_oui_t;

static const cam_oui_t s_cam_ouis[] = {
    {{0x24,0x0A,0xC4}, "Espressif"}, {{0x30,0xAE,0xA4}, "Espressif"}, {{0x7C,0x9E,0xBD}, "Espressif"},
    {{0xA4,0xCF,0x12}, "Espressif"}, {{0xC8,0xF0,0x9E}, "Espressif"}, {{0xDC,0xDA,0x0C}, "Espressif"},
    {{0x58,0x8C,0x81}, "Espressif"}, {{0xD8,0x1F,0x12}, "TuyaCam"},   {{0x10,0xD5,0x61}, "TuyaCam"},
    {{0x50,0x8A,0x06}, "TuyaCam"},   {{0x70,0x89,0x76}, "TuyaCam"},   {{0x28,0x57,0xBE}, "Hikvision"},
    {{0x4C,0xBD,0x8F}, "Hikvision"}, {{0xC0,0x56,0xE3}, "Hikvision"}, {{0xBC,0xAD,0x28}, "Hikvision"},
    {{0x3C,0xEF,0x8C}, "Dahua"},     {{0xA0,0xBD,0x1D}, "Dahua"},     {{0xE0,0x50,0x8B}, "Dahua"},
    {{0x2C,0xAA,0x8E}, "WyzeCam"},   {{0x7C,0x78,0xB2}, "WyzeCam"},   {{0xD0,0x3F,0x27}, "WyzeCam"},
    {{0x78,0x11,0xDC}, "XiaomiCam"}, {{0xEC,0x71,0xDB}, "Reolink"},   {{0xB4,0x6D,0x83}, "Reolink"},
    {{0xF4,0xB8,0x5E}, "BlinkCam"},  {{0x00,0x40,0x8C}, "AxisCam"},   {{0xAC,0xCC,0x8E}, "AxisCam"},
    {{0x34,0x3E,0xA4}, "RingCam"},   {{0x50,0xDC,0xE7}, "RingCam"},   {{0xB0,0x09,0xDA}, "RingCam"},
    {{0x9C,0x3D,0xCF}, "ArloCam"},   {{0x00,0x62,0x6E}, "Foscam"},    {{0xE8,0xAB,0xFA}, "ShenzhCam"},
};

/* NVS-persisted RF Fingerprint Zone */
typedef struct {
    char name[14];
    uint8_t count;
    uint8_t has_gps;
    double lat;
    double lon;
    uint64_t anchors[GW_ZONE_ANCHORS];
} rf_zone_rec_t;

typedef struct {
    uint8_t count;
    rf_zone_rec_t zones[GW_MAX_ZONES];
} rf_zone_db_t;

static rf_zone_db_t s_zones;
static volatile bool s_scan_done = false;
static volatile bool s_scan_busy = false;
static uint32_t s_scan_cd = 0;
static uint32_t s_ed_sweeps = 0;

/* Reference baseline & motion sentry state */
static bool s_ref_valid = false;
static double s_ref_lat = 0.0, s_ref_lon = 0.0;
static uint64_t s_ref_anchors[GW_MAX_EMITTERS];
static uint8_t s_ref_cnt = 0;
static double s_prev_lat = 0.0, s_prev_lon = 0.0;
static uint64_t s_prev_fix_ms = 0;
static bool s_has_prev_rssi = false;
static int8_t s_prev_top_rssi = -90;
static float s_ema_mot = 0.0f;
static bool s_sentry_armed = false;
static uint8_t s_sentry_arming_s = 0;
static uint32_t s_last_breach_s = 0;

/* Keep Wi-Fi scan records static (off task stack) */
static wifi_ap_record_t s_ap_recs[GW_MAX_EMITTERS];
static uint8_t s_last_em_cnt = 0;
static gw_emitter_t s_last_em[GW_MAX_EMITTERS];

static uint64_t mac_to_u64(const uint8_t m[6])
{
    return ((uint64_t)m[0] << 40) | ((uint64_t)m[1] << 32) | ((uint64_t)m[2] << 24) |
           ((uint64_t)m[3] << 16) | ((uint64_t)m[4] << 8)  | (uint64_t)m[5];
}

static const char *lookup_cam_oui(const uint8_t m[6])
{
    for (size_t i = 0; i < sizeof(s_cam_ouis) / sizeof(s_cam_ouis[0]); i++) {
        if (memcmp(m, s_cam_ouis[i].oui, 3) == 0) return s_cam_ouis[i].vendor;
    }
    return NULL;
}

static float haversine_m(double lat1, double lon1, double lat2, double lon2)
{
    const double R = 6371000.0;
    const double d2r = 0.017453292519943295;
    double dlat = (lat2 - lat1) * d2r;
    double dlon = (lon2 - lon1) * d2r;
    double a = sin(dlat * 0.5) * sin(dlat * 0.5) +
               cos(lat1 * d2r) * cos(lat2 * d2r) * sin(dlon * 0.5) * sin(dlon * 0.5);
    double c = 2.0 * atan2(sqrt(a), sqrt(a < 1.0 ? 1.0 - a : 0.0));
    return (float)(R * c);
}

static void zones_load(void)
{
    memset(&s_zones, 0, sizeof(s_zones));
    nvs_handle_t h;
    if (nvs_open("gw_zones", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_zones);
        if (nvs_get_blob(h, "db", &s_zones, &sz) != ESP_OK || s_zones.count > GW_MAX_ZONES) {
            memset(&s_zones, 0, sizeof(s_zones));
        }
        nvs_close(h);
    }
}

static void zones_save(void)
{
    nvs_handle_t h;
    if (nvs_open("gw_zones", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "db", &s_zones, sizeof(s_zones));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void wifi_evt_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == WIFI_EVENT_SCAN_DONE) {
        s_scan_done = true;
        s_scan_busy = false;
    }
}

static void start_wifi_scan_async(void)
{
    if (s_scan_busy || adv_vault_is_active() || adv_csi_is_active()) return;
    wifi_scan_config_t cfg = {
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = 30,
        .scan_time.active.max = 90,
    };
    if (esp_wifi_scan_start(&cfg, false) == ESP_OK) {
        s_scan_busy = true;
    }
}

static void harvest_wifi_scan(void)
{
    if (!s_scan_done) return;
    s_scan_done = false;

    uint16_t num = GW_MAX_EMITTERS;
    if (esp_wifi_scan_get_ap_records(&num, s_ap_recs) != ESP_OK) return;

    uint8_t cnt = 0;
    for (uint16_t i = 0; i < num && cnt < GW_MAX_EMITTERS; i++) {
        const wifi_ap_record_t *ap = &s_ap_recs[i];
        gw_emitter_t *em = &s_last_em[cnt];
        memset(em, 0, sizeof(*em));
        memcpy(em->mac, ap->bssid, 6);
        snprintf(em->mac_str, sizeof(em->mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 ap->bssid[0], ap->bssid[1], ap->bssid[2],
                 ap->bssid[3], ap->bssid[4], ap->bssid[5]);
        em->proto = 0;
        em->channel = ap->primary;
        em->rssi = ap->rssi;
        em->peak_rssi = ap->rssi;
        em->hidden = (ap->ssid[0] == '\0');
        const char *oui = lookup_cam_oui(ap->bssid);
        int sc = 0;
        if (oui) {
            snprintf(em->label, sizeof(em->label), "%s", oui);
            sc += 35;
        } else if (em->hidden) {
            snprintf(em->label, sizeof(em->label), "<hidden>");
        } else {
            snprintf(em->label, sizeof(em->label), "%.19s", (const char *)ap->ssid);
        }
        if (em->hidden) sc += 22;
        if (em->rssi >= -58) sc += 14;
        em->cam_score = (uint8_t)(sc > 100 ? 100 : sc);
        em->pps = 2;
        cnt++;
    }

    /* Sort by (cam_score desc, rssi desc) */
    for (uint8_t i = 0; i < cnt; i++) {
        for (uint8_t j = i + 1; j < cnt; j++) {
            bool swap = (s_last_em[j].cam_score > s_last_em[i].cam_score) ||
                        (s_last_em[j].cam_score == s_last_em[i].cam_score &&
                         s_last_em[j].rssi > s_last_em[i].rssi);
            if (swap) {
                gw_emitter_t tmp = s_last_em[i];
                s_last_em[i] = s_last_em[j];
                s_last_em[j] = tmp;
            }
        }
    }
    s_last_em_cnt = cnt;
}

esp_err_t adv_standalone_init(gw_state_t *st)
{
    zones_load();
    st->zone_saved_cnt = s_zones.count;
    st->csi_thresh = 45;
    st->geiger_audio = true;
    snprintf(st->sim_mode, sizeof(st->sim_mode), "off");
    snprintf(st->led_mode, sizeof(st->led_mode), "normal");
    snprintf(st->summary, sizeof(st->summary), "Scanning 2.4G Wi-Fi (Standalone)...");
    for (int i = 0; i < 16; i++) {
        st->ed_dbm[i] = -94;
        st->ed_base[i] = -94.0f;
    }

    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;

    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, wifi_evt_handler, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    start_wifi_scan_async();
    ESP_LOGI(TAG, "Standalone Wi-Fi scanner started (%u saved RF zones)", s_zones.count);
    return ESP_OK;
}

void adv_standalone_refresh_emitters(gw_state_t *st)
{
    harvest_wifi_scan();
    if (++s_scan_cd >= 4) {
        s_scan_cd = 0;
        start_wifi_scan_async();
    }
    if (s_last_em_cnt > 0) {
        st->emitter_cnt = s_last_em_cnt;
        memcpy(st->emitters, s_last_em, sizeof(gw_emitter_t) * s_last_em_cnt);
    }
}

static void make_sim_sats(gw_state_t *st, bool uniform, bool jammed)
{
    static const struct { char c; uint8_t prn; int8_t el; uint16_t az; } specs[10] = {
        {'G', 3, 72, 20},  {'G', 8, 61, 145}, {'G', 14, 48, 260}, {'G', 21, 22, 65},
        {'G', 27, 16, 310},{'G', 32, 35, 195},{'R', 65, 58, 95},  {'R', 72, 18, 230},
        {'E', 11, 52, 318},{'B', 19, 28, 125},
    };
    uint8_t cnt = 0;
    float sum = 0.0f;
    for (int i = 0; i < 10; i++) {
        if (jammed && i >= 4) continue;
        if (uniform && specs[i].c != 'G') continue;
        uint8_t snr = jammed ? (uint8_t)(12 + (i % 3))
                    : uniform ? (uint8_t)(43 + (i % 2))
                              : (uint8_t)(22 + (specs[i].el * 24) / 90);
        st->sky_sats[cnt].constell = specs[i].c;
        st->sky_sats[cnt].prn = specs[i].prn;
        st->sky_sats[cnt].el = specs[i].el;
        st->sky_sats[cnt].az = specs[i].az;
        st->sky_sats[cnt].snr = snr;
        sum += (float)snr;
        cnt++;
    }
    st->sky_cnt = cnt;
    st->sats = cnt;
    if (cnt > 0) {
        float mean = sum / (float)cnt;
        float var = 0.0f;
        for (uint8_t i = 0; i < cnt; i++) {
            float d = (float)st->sky_sats[i].snr - mean;
            var += d * d;
        }
        st->snr_mean = mean;
        st->snr_sd = sqrtf(var / (float)cnt);
    } else {
        st->snr_mean = 0.0f;
        st->snr_sd = 0.0f;
    }
}

static void apply_sim(gw_state_t *st)
{
    uint32_t t = ++s_sim_tick;
    const double base_lat = 30.26720, base_lon = -97.74310;
    st->has_fix = true;
    st->alt_m = 165.0f;
    st->drone_cnt = 0;
    st->drone_top.uas_id[0] = '\0';

    if (strcmp(st->sim_mode, "walk") == 0) {
        st->lat = base_lat + t * 0.000012;
        st->lon = base_lon + t * 0.000008;
        st->speed_mps = 1.4f;
        make_sim_sats(st, false, false);
    } else if (strcmp(st->sim_mode, "teleport") == 0) {
        if (t < 5) {
            st->lat = base_lat; st->lon = base_lon; st->speed_mps = 1.2f;
        } else {
            st->lat = base_lat + 0.018; st->lon = base_lon - 0.022; st->speed_mps = 420.0f;
        }
        make_sim_sats(st, false, false);
    } else if (strcmp(st->sim_mode, "snr") == 0) {
        st->lat = base_lat + t * 0.00001; st->lon = base_lon; st->speed_mps = 1.5f;
        make_sim_sats(st, t >= 5, false);
    } else if (strcmp(st->sim_mode, "jam") == 0) {
        st->lat = base_lat; st->lon = base_lon; st->speed_mps = 0.5f;
        make_sim_sats(st, false, t >= 5);
    } else if (strcmp(st->sim_mode, "drone") == 0) {
        st->lat = base_lat; st->lon = base_lon; st->speed_mps = 0.0f;
        make_sim_sats(st, false, false);
        st->drone_cnt = 1;
        snprintf(st->drone_top.uas_id, sizeof(st->drone_top.uas_id), "1581F5FJD239A001");
        st->drone_top.dist_m = (int16_t)(180 + (int)(40.0f * sinf((float)t * 0.25f)));
        st->drone_top.agl_m = 72;
        st->drone_top.speed_mps = 14.2f;
        st->drone_top.rssi = -62;
    }
}

bool adv_standalone_step_1hz(gw_state_t *st)
{
    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000);
    uint32_t up_s = (uint32_t)(now_ms / 1000);
    st->uptime_s = up_s;
    bool alert_trigger = false;

    adv_standalone_refresh_emitters(st);
    st->wifi_cnt = st->emitter_cnt;
    st->ble_cnt = 0;
    st->i154_cnt = 0;
    st->cam_suspects = 0;
    st->top_cam_score = 0;
    bool prev_watch = st->watch_hit;
    st->watch_hit = false;
    st->watch_hit_label[0] = '\0';
    for (uint8_t i = 0; i < st->emitter_cnt; i++) {
        if (adv_opsec_is_ignored(st->emitters[i].mac)) continue;
        if (st->emitters[i].cam_score > st->top_cam_score) {
            st->top_cam_score = st->emitters[i].cam_score;
        }
        if (st->emitters[i].cam_score >= 50) st->cam_suspects++;
        if (adv_opsec_is_watched(st->emitters[i].mac)) {
            st->watch_hit = true;
            snprintf(st->watch_hit_label, sizeof(st->watch_hit_label), "%s", st->emitters[i].label);
        }
    }
    if (st->watch_hit && !prev_watch) alert_trigger = true;

    /* 16-bin 2.4 GHz occupancy spectrum derived from real Wi-Fi APs */
    bool sim_on = (strcmp(st->sim_mode, "off") != 0);
    int sim_boost = (strcmp(st->sim_mode, "jam") == 0 && s_sim_tick >= 5) ? 22 : 0;
    int8_t ed[16];
    for (int i = 0; i < 16; i++) ed[i] = (int8_t)(-94 + sim_boost);
    for (uint8_t i = 0; i < st->emitter_cnt; i++) {
        uint8_t ch = st->emitters[i].channel;
        if (ch >= 1 && ch <= 13) {
            int center = (int)lroundf((ch - 1) * 1.15f + 1.0f);
            if (center < 0) center = 0;
            if (center > 15) center = 15;
            for (int d = -1; d <= 1; d++) {
                int idx = center + d;
                if (idx >= 0 && idx < 16) {
                    int val = st->emitters[i].rssi - (d ? 6 : 0) + sim_boost;
                    if (val < -95) val = -95;
                    if (val > -15) val = -15;
                    if (val > ed[idx]) ed[idx] = (int8_t)val;
                }
            }
        }
    }

    /* Only advance baseline once real scan or sim data exists (prevents startup false-jam!) */
    if (st->emitter_cnt > 0 || sim_on) {
        s_ed_sweeps++;
    }
    float sum_d = 0.0f;
    int elevated = 0;
    int8_t pk = -100;
    for (int i = 0; i < 16; i++) {
        st->ed_dbm[i] = ed[i];
        if (ed[i] > pk) pk = ed[i];
        if (s_ed_sweeps == 0) {
            st->ed_base[i] = (float)ed[i];
        } else if (s_ed_sweeps <= 4) {
            st->ed_base[i] = (s_ed_sweeps == 1) ? (float)ed[i] : (st->ed_base[i] * 0.5f + ed[i] * 0.5f);
        } else {
            float delta = (float)ed[i] - st->ed_base[i];
            sum_d += delta;
            if (delta >= 14.0f) elevated++;
            if (delta < 10.0f) st->ed_base[i] = st->ed_base[i] * 0.94f + (float)ed[i] * 0.06f;
        }
    }
    st->ed_peak_dbm = pk;
    st->ed_delta_db = (s_ed_sweeps > 4) ? (sum_d / 16.0f) : 0.0f;

    /* Native ESP32-S3 hardware CSI (when active) or AP-RSSI Motion fallback */
    if (adv_csi_is_active()) {
        adv_csi_snap_t cs;
        adv_csi_tick_1hz(&cs);
        st->csi_s3_active = cs.active;
        st->csi_s3_ch     = cs.channel;
        st->csi_mot       = cs.motion_score;
        st->csi_state     = cs.state;
        st->csi_cal_pct   = cs.cal_pct;
        st->csi_rel       = cs.reliability;
        st->csi_presence  = cs.presence;
        st->csi_targets   = cs.target_count;
        st->csi_amp       = cs.amp_score;
        st->csi_phase     = cs.phase_score;
        st->csi_corr      = cs.corr_score;
        for (int i = 0; i < 4; i++) {
            st->csi_path_sc[i]   = cs.path_score[i];
            st->csi_path_rssi[i] = cs.path_rssi[i];
            st->csi_path_id[i]   = cs.path_id[i];
        }
        st->csi_vit_bpm      = cs.vitals_bpm;
        st->csi_vit_conf     = cs.vitals_conf;
        st->csi_vit_wave_len = cs.vitals_wave_len;
        memcpy(st->csi_vit_wave, cs.vitals_wave, sizeof(st->csi_vit_wave));
        st->csi_alert     = (cs.state == CSI_STATE_MOTION) ||
                            (cs.motion_score >= st->csi_thresh && cs.state >= CSI_STATE_STILL);
    } else {
        st->csi_s3_active = false;
        st->csi_targets   = 0;
        st->csi_presence  = false;
        st->csi_state     = CSI_STATE_STILL;
        st->csi_cal_pct   = 100;
        st->csi_rel       = 0;
        if (st->emitter_cnt > 0) {
            int8_t top = -100;
            for (uint8_t i = 0; i < st->emitter_cnt; i++) {
                if (st->emitters[i].rssi > top) top = st->emitters[i].rssi;
            }
            if (s_has_prev_rssi) {
                int diff = abs((int)top - (int)s_prev_top_rssi);
                float inst = (float)(diff * 12);
                if (inst > 100.0f) inst = 100.0f;
                s_ema_mot = s_ema_mot * 0.65f + inst * 0.35f;
            }
            s_prev_top_rssi = top;
            s_has_prev_rssi = true;
        } else {
            s_ema_mot *= 0.8f;
        }
        st->csi_mot = (uint8_t)(s_ema_mot > 100.0f ? 100 : (s_ema_mot < 0.0f ? 0 : (int)s_ema_mot));
        st->csi_alert = (st->csi_mot >= st->csi_thresh);
    }
    if (st->csi_hist_len < GW_MAX_HIST) {
        st->csi_hist[st->csi_hist_len++] = st->csi_mot;
    } else {
        memmove(st->csi_hist, st->csi_hist + 1, GW_MAX_HIST - 1);
        st->csi_hist[GW_MAX_HIST - 1] = st->csi_mot;
    }

    /* Sentry state machine (uses confirmed CSI motion when hardware CSI is active) */
    bool breach_cond = st->csi_s3_active
        ? (st->csi_state != CSI_STATE_CAL && st->csi_state != CSI_STATE_LOWDATA &&
           st->csi_mot >= st->csi_thresh &&
           (st->csi_state == CSI_STATE_MOTION || st->csi_mot >= (uint8_t)(st->csi_thresh + 12)))
        : (st->csi_mot >= st->csi_thresh);
    if (s_sentry_armed) {
        if (s_sentry_arming_s > 0) {
            s_sentry_arming_s--;
            st->sentry_state = s_sentry_arming_s ? s_sentry_arming_s : 10;
        } else if (breach_cond) {
            st->sentry_state = 11;
            if (s_last_breach_s == 0 || up_s >= s_last_breach_s + 4) {
                st->breach_cnt++;
                s_last_breach_s = up_s;
                if (st->breach_log_cnt < GW_MAX_BREACHES) {
                    st->breach_log[st->breach_log_cnt++] = (gw_breach_t){up_s, st->csi_mot};
                } else {
                    memmove(st->breach_log, st->breach_log + 1, sizeof(gw_breach_t) * (GW_MAX_BREACHES - 1));
                    st->breach_log[GW_MAX_BREACHES - 1] = (gw_breach_t){up_s, st->csi_mot};
                }
                alert_trigger = true;
            }
        } else {
            st->sentry_state = (s_last_breach_s && up_s <= s_last_breach_s + 6) ? 11 : 10;
        }
    } else {
        st->sentry_state = 0;
    }

    /* Foxhunt tracking */
    if (st->fox_active && st->fox_mac[0]) {
        bool found = false;
        for (uint8_t i = 0; i < st->emitter_cnt; i++) {
            if (strcasecmp(st->emitters[i].mac_str, st->fox_mac) == 0) {
                st->fox_rssi = st->emitters[i].rssi;
                if (st->fox_rssi > st->fox_peak) st->fox_peak = st->fox_rssi;
                st->fox_pps = 2;
                found = true;
                break;
            }
        }
        if (!found) st->fox_pps = 0;
    }

    /* GNSS simulator */
    if (sim_on) {
        apply_sim(st);
    } else {
        s_sim_tick = 0;
        st->has_fix = false;
        st->sats = 0;
        st->sky_cnt = 0;
        st->snr_mean = 0.0f;
        st->snr_sd = 0.0f;
        st->drone_cnt = 0;
    }

    /* Evaluate saved RF Fingerprint Zones */
    uint64_t cur_ids[GW_MAX_EMITTERS];
    uint8_t cur_cnt = 0;
    for (uint8_t i = 0; i < st->emitter_cnt; i++) {
        if (st->emitters[i].rssi >= -90) cur_ids[cur_cnt++] = mac_to_u64(st->emitters[i].mac);
    }
    st->zone_name[0] = '\0';
    st->zone_pct = 0;
    st->zone_conflict = false;
    st->zone_saved_cnt = s_zones.count;
    float zdist = 0.0f;
    for (uint8_t z = 0; z < s_zones.count; z++) {
        const rf_zone_rec_t *zr = &s_zones.zones[z];
        if (zr->count == 0) continue;
        uint8_t shared = 0;
        for (uint8_t a = 0; a < zr->count; a++) {
            for (uint8_t b = 0; b < cur_cnt; b++) {
                if (zr->anchors[a] == cur_ids[b]) { shared++; break; }
            }
        }
        uint8_t pct = (uint8_t)((shared * 100U) / zr->count);
        if (shared >= 2 && pct >= 35 && pct > st->zone_pct) {
            st->zone_pct = pct;
            snprintf(st->zone_name, sizeof(st->zone_name), "%s", zr->name);
            if (st->has_fix && zr->has_gps && pct >= 50) {
                float d = haversine_m(zr->lat, zr->lon, st->lat, st->lon);
                if (d > 300.0f) { st->zone_conflict = true; zdist = d; }
            }
        }
    }

    /* 6-Sensor Fusion */
    uint8_t prev_lvl = st->level;
    st->s_rf = st->s_kin = st->s_snr = st->s_clk = st->s_con = st->s_jam = 0;
    char reason[64] = "";

    if (st->has_fix && cur_cnt >= 2) {
        if (!s_ref_valid) {
            s_ref_valid = true;
            s_ref_lat = st->lat; s_ref_lon = st->lon;
            s_ref_cnt = cur_cnt;
            memcpy(s_ref_anchors, cur_ids, sizeof(uint64_t) * cur_cnt);
        }
        uint8_t shared = 0;
        for (uint8_t a = 0; a < s_ref_cnt; a++) {
            for (uint8_t b = 0; b < cur_cnt; b++) {
                if (s_ref_anchors[a] == cur_ids[b]) { shared++; break; }
            }
        }
        uint8_t uni = (uint8_t)(s_ref_cnt + cur_cnt - shared);
        float jacc = uni ? ((float)shared / (float)uni) : 0.0f;
        float disp = haversine_m(s_ref_lat, s_ref_lon, st->lat, st->lon);
        st->jacc_pct = (uint8_t)(jacc * 100.0f);
        st->disp_m = disp;
        if (disp >= 180.0f && jacc >= 0.55f && shared >= 2) {
            int sc = (int)(65.0f + (jacc - 0.5f) * 70.0f);
            st->s_rf = (uint8_t)(sc > 100 ? 100 : sc);
            snprintf(reason, sizeof(reason), "RF-ANCHOR SPOOF");
        } else if (disp >= 180.0f && jacc < 0.35f) {
            s_ref_lat = st->lat; s_ref_lon = st->lon;
            s_ref_cnt = cur_cnt;
            memcpy(s_ref_anchors, cur_ids, sizeof(uint64_t) * cur_cnt);
        }
    } else {
        st->jacc_pct = 0;
        st->disp_m = 0.0f;
    }

    if (st->zone_conflict) {
        if (st->s_rf < 90) st->s_rf = 90;
        snprintf(reason, sizeof(reason), "ZONE '%s' SPOOF (%dm)", st->zone_name, (int)zdist);
    }

    if (st->has_fix) {
        if (s_prev_fix_ms > 0 && (now_ms - s_prev_fix_ms) >= 500) {
            float dt = (float)(now_ms - s_prev_fix_ms) / 1000.0f;
            float v = haversine_m(s_prev_lat, s_prev_lon, st->lat, st->lon) / dt;
            if (v > 65.0f || st->speed_mps > 65.0f) {
                st->s_kin = 90;
                if (!reason[0]) snprintf(reason, sizeof(reason), "TELEPORT JUMP");
            }
        }
        s_prev_lat = st->lat; s_prev_lon = st->lon; s_prev_fix_ms = now_ms;
    }

    if (st->sats >= 5 && st->snr_mean >= 34.0f && st->snr_sd < 2.2f) {
        st->s_snr = 85;
        if (!reason[0]) snprintf(reason, sizeof(reason), "UNIFORM-SNR SDR SPOOF");
    }

    if (st->has_fix && st->sats <= 4 && st->snr_mean < 18.0f) {
        st->s_con = 75;
        if (!reason[0]) snprintf(reason, sizeof(reason), "L1 SNR COLLAPSE");
    }

    if (st->ed_delta_db >= 14.0f || elevated >= 6) {
        int sc = (int)(60.0f + st->ed_delta_db * 2.0f);
        st->s_jam = (uint8_t)(sc > 100 ? 100 : sc);
        if (!reason[0]) snprintf(reason, sizeof(reason), "2.4G RF JAMMING");
    }

    uint8_t scs[6] = {st->s_rf, st->s_kin, st->s_snr, st->s_clk, st->s_con, st->s_jam};
    uint8_t top = 0, active = 0;
    for (int i = 0; i < 6; i++) {
        if (scs[i] > top) top = scs[i];
        if (scs[i] >= 45) active++;
    }
    int fused = top + (active >= 2 ? 15 : 0);
    if (fused > 100) fused = 100;
    st->score = (uint8_t)fused;
    st->level = (fused >= 75) ? 3 : (fused >= 50) ? 2 : (fused >= 25) ? 1 : 0;

    if (reason[0]) {
        snprintf(st->summary, sizeof(st->summary), "%s", reason);
    } else if (st->has_fix) {
        snprintf(st->summary, sizeof(st->summary), "Nominal: GNSS verified (%u RF)", st->wifi_cnt);
    } else if (st->zone_name[0]) {
        snprintf(st->summary, sizeof(st->summary), "Indoor RF Zone: %s (%u%%)", st->zone_name, st->zone_pct);
    } else {
        snprintf(st->summary, sizeof(st->summary), "Standalone Wi-Fi scan (%u APs)", st->wifi_cnt);
    }

    if (st->level >= 3 && prev_lvl < 3) alert_trigger = true;
    return alert_trigger;
}

void adv_standalone_cycle_sim(gw_state_t *st)
{
    s_sim_idx = (s_sim_idx + 1) % 6;
    snprintf(st->sim_mode, sizeof(st->sim_mode), "%s", s_sim_modes[s_sim_idx]);
    s_sim_tick = 0;
    adv_standalone_reset_baseline();
}

bool adv_standalone_save_zone(gw_state_t *st, char *saved_name_out, size_t out_sz)
{
    uint64_t ids[GW_ZONE_ANCHORS];
    uint8_t n = 0;
    for (uint8_t i = 0; i < st->emitter_cnt && n < GW_ZONE_ANCHORS; i++) {
        if (st->emitters[i].rssi >= -90) ids[n++] = mac_to_u64(st->emitters[i].mac);
    }
    if (n < 2) return false;

    uint8_t slot = (s_zones.count < GW_MAX_ZONES) ? s_zones.count++ : (GW_MAX_ZONES - 1);
    rf_zone_rec_t *zr = &s_zones.zones[slot];
    memset(zr, 0, sizeof(*zr));
    snprintf(zr->name, sizeof(zr->name), "ZONE%u", (unsigned)(slot + 1));
    zr->count = n;
    zr->has_gps = st->has_fix ? 1 : 0;
    zr->lat = st->lat;
    zr->lon = st->lon;
    memcpy(zr->anchors, ids, sizeof(uint64_t) * n);
    zones_save();
    st->zone_saved_cnt = s_zones.count;
    if (saved_name_out && out_sz > 0) snprintf(saved_name_out, out_sz, "%s", zr->name);
    return true;
}

void adv_standalone_toggle_sentry(void)
{
    s_sentry_armed = !s_sentry_armed;
    s_sentry_arming_s = s_sentry_armed ? 5 : 0;
}

bool adv_standalone_is_sentry_armed(void)
{
    return s_sentry_armed;
}

uint8_t adv_standalone_best_channel(void)
{
    int8_t best_rssi = -127;
    uint8_t best_ch = 6;
    for (uint8_t i = 0; i < s_last_em_cnt; i++) {
        if (s_last_em[i].channel >= 1 && s_last_em[i].channel <= 13 &&
            s_last_em[i].rssi > best_rssi) {
            best_rssi = s_last_em[i].rssi;
            best_ch = s_last_em[i].channel;
        }
    }
    return best_ch;
}

void adv_standalone_clear_breaches(gw_state_t *st)
{
    st->breach_cnt = 0;
    st->breach_log_cnt = 0;
    s_last_breach_s = 0;
}

void adv_standalone_recal_motion(void)
{
    s_has_prev_rssi = false;
    s_ema_mot = 0.0f;
    adv_csi_recalibrate();
}

void adv_standalone_reset_baseline(void)
{
    s_ref_valid = false;
    s_prev_fix_ms = 0;
}

void adv_standalone_reload_zones(gw_state_t *st)
{
    zones_load();
    if (st) {
        st->zone_saved_cnt = s_zones.count;
        st->zone_name[0] = '\0';
        st->zone_pct = 0;
        st->zone_conflict = false;
        st->breach_cnt = 0;
        st->breach_log_cnt = 0;
        st->watch_hit = false;
        st->watch_hit_label[0] = '\0';
    }
}
