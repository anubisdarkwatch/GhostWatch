#include "cam_foxhunt.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "cam_fox";

static SemaphoreHandle_t s_mtx = NULL;
static cam_candidate_t   s_tracks[CAM_MAX_TRACKS];

static bool     s_fox_active = false;
static uint8_t  s_fox_mac[6];
static char     s_fox_label[16] = "";
static int8_t   s_fox_rssi = -100;
static int8_t   s_fox_peak = -100;
static uint16_t s_fox_cur_pkts = 0;
static uint16_t s_fox_last_pps = 0;
static uint64_t s_fox_last_ms = 0;
static uint8_t  s_fox_idx = 0;

/* Common IP / spy-camera & IoT video module OUIs (first 3 MAC bytes) */
typedef struct {
    uint8_t o0, o1, o2;
    const char *vendor;
} cam_oui_t;

static const cam_oui_t k_cam_ouis[] = {
    /* Espressif (ESP32-CAM / DIY spy cams) */
    {0x24, 0x0A, 0xC4, "Espressif"}, {0x30, 0xAE, 0xA4, "Espressif"},
    {0x7C, 0x9E, 0xBD, "Espressif"}, {0xA4, 0xCF, 0x12, "Espressif"},
    {0xC8, 0xF0, 0x9E, "Espressif"}, {0xDC, 0xDA, 0x0C, "Espressif"},
    {0x58, 0x8C, 0x81, "Espressif"},
    /* Tuya / Hangzhou / SmartLife mini cams */
    {0xD8, 0x1F, 0x12, "TuyaCam"},   {0x10, 0xD5, 0x61, "TuyaCam"},
    {0x50, 0x8A, 0x06, "TuyaCam"},   {0x70, 0x89, 0x76, "TuyaCam"},
    /* Hikvision */
    {0x28, 0x57, 0xBE, "Hikvision"}, {0x4C, 0xBD, 0x8F, "Hikvision"},
    {0xC0, 0x56, 0xE3, "Hikvision"}, {0xBC, 0xAD, 0x28, "Hikvision"},
    /* Dahua */
    {0x3C, 0xEF, 0x8C, "Dahua"},     {0xA0, 0xBD, 0x1D, "Dahua"},
    {0xE0, 0x50, 0x8B, "Dahua"},
    /* Wyze / Xiaomi / Yi / Blink / Ring / Reolink / Arlo / Axis */
    {0x2C, 0xAA, 0x8E, "WyzeCam"},   {0x7C, 0x78, 0xB2, "WyzeCam"},
    {0xD0, 0x3F, 0x27, "WyzeCam"},   {0x78, 0x11, 0xDC, "XiaomiCam"},
    {0xEC, 0x71, 0xDB, "Reolink"},   {0xB4, 0x6D, 0x83, "Reolink"},
    {0xF4, 0xB8, 0x5E, "BlinkCam"},  {0x00, 0x40, 0x8C, "AxisCam"},
    {0xAC, 0xCC, 0x8E, "AxisCam"},   {0x34, 0x3E, 0xA4, "RingCam"},
    {0x50, 0xDC, 0xE7, "RingCam"},   {0xB0, 0x09, 0xDA, "RingCam"},
    {0x9C, 0x3D, 0xCF, "ArloCam"},   {0x00, 0x62, 0x6E, "Foscam"},
    {0xE8, 0xAB, 0xFA, "ShenzhCam"}, {0x00, 0x12, 0x17, "CamMod"},
};

static const char *lookup_cam_oui(const uint8_t mac[6])
{
    for (size_t i = 0; i < sizeof(k_cam_ouis) / sizeof(k_cam_ouis[0]); i++) {
        if (k_cam_ouis[i].o0 == mac[0] &&
            k_cam_ouis[i].o1 == mac[1] &&
            k_cam_ouis[i].o2 == mac[2]) {
            return k_cam_ouis[i].vendor;
        }
    }
    return NULL;
}

static bool is_multicast_or_zero(const uint8_t mac[6])
{
    if (mac[0] & 0x01) return true; /* Multicast / broadcast */
    return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0;
}

void cam_foxhunt_init(void)
{
    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutex();
    }
    memset(s_tracks, 0, sizeof(s_tracks));
    s_fox_active = false;
    ESP_LOGI(TAG, "Hidden camera stream detector & RSSI Geiger Foxhunt ready");
}

void cam_foxhunt_observe_wifi(const uint8_t mac[6], int8_t rssi_dbm, uint8_t channel,
                              uint16_t pkt_len, bool is_data, bool is_hidden_beacon,
                              uint64_t now_ms)
{
    if (!mac || is_multicast_or_zero(mac)) return;
    if (!s_mtx || xSemaphoreTake(s_mtx, 0) != pdTRUE) return;

    /* 1. Fast path for active Foxhunt target */
    if (s_fox_active && memcmp(mac, s_fox_mac, 6) == 0) {
        s_fox_rssi = (s_fox_last_ms == 0 || (now_ms - s_fox_last_ms) > 2000ULL)
                   ? rssi_dbm
                   : (int8_t)((s_fox_rssi * 2 + rssi_dbm) / 3);
        if (rssi_dbm > s_fox_peak) s_fox_peak = rssi_dbm;
        s_fox_cur_pkts++;
        s_fox_last_ms = now_ms;
    }

    /* 2. Track active data-streaming transmitters, camera OUIs, or hidden AP beacons */
    const char *oui_v = lookup_cam_oui(mac);
    if (!is_data && !oui_v && !is_hidden_beacon) {
        xSemaphoreGive(s_mtx);
        return;
    }
    if (rssi_dbm < -86) {
        xSemaphoreGive(s_mtx);
        return;
    }

    int slot = -1;
    int free_slot = -1;
    int evict_slot = 0;
    uint8_t lowest_score = 255;
    uint64_t oldest_ms = UINT64_MAX;

    for (int i = 0; i < CAM_MAX_TRACKS; i++) {
        if (s_tracks[i].used && memcmp(s_tracks[i].mac, mac, 6) == 0) {
            slot = i;
            break;
        }
        if (!s_tracks[i].used && free_slot < 0) {
            free_slot = i;
        }
        if (s_tracks[i].used) {
            if (s_tracks[i].cam_score < lowest_score ||
                (s_tracks[i].cam_score == lowest_score && s_tracks[i].last_seen_ms < oldest_ms)) {
                lowest_score = s_tracks[i].cam_score;
                oldest_ms = s_tracks[i].last_seen_ms;
                evict_slot = i;
            }
        }
    }

    if (slot < 0) {
        slot = (free_slot >= 0) ? free_slot : evict_slot;
        cam_candidate_t *c = &s_tracks[slot];
        memset(c, 0, sizeof(*c));
        c->used = true;
        memcpy(c->mac, mac, 6);
        if (oui_v) {
            strncpy(c->vendor, oui_v, sizeof(c->vendor) - 1);
            c->cam_oui = true;
        } else {
            strncpy(c->vendor, "Stream", sizeof(c->vendor) - 1);
        }
        c->rssi_dbm = rssi_dbm;
        c->peak_rssi_dbm = rssi_dbm;
    }

    cam_candidate_t *c = &s_tracks[slot];
    c->rssi_dbm = (int8_t)((c->rssi_dbm * 3 + rssi_dbm) / 4);
    if (rssi_dbm > c->peak_rssi_dbm) c->peak_rssi_dbm = rssi_dbm;
    if (channel > 0) c->channel = channel;
    if (is_hidden_beacon) c->hidden_ssid = true;
    if (is_data) {
        if (c->cur_sec_pkts < 65000) c->cur_sec_pkts++;
        c->cur_sec_bytes += pkt_len;
    }
    c->last_seen_ms = now_ms;

    xSemaphoreGive(s_mtx);
}

void cam_foxhunt_observe_ble(const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms)
{
    if (!mac || !s_fox_active) return;
    if (!s_mtx || xSemaphoreTake(s_mtx, 0) != pdTRUE) return;

    if (memcmp(mac, s_fox_mac, 6) == 0) {
        s_fox_rssi = (s_fox_last_ms == 0 || (now_ms - s_fox_last_ms) > 2000ULL)
                   ? rssi_dbm
                   : (int8_t)((s_fox_rssi * 2 + rssi_dbm) / 3);
        if (rssi_dbm > s_fox_peak) s_fox_peak = rssi_dbm;
        s_fox_cur_pkts++;
        s_fox_last_ms = now_ms;
    }
    xSemaphoreGive(s_mtx);
}

void cam_foxhunt_tick_1hz(uint64_t now_ms)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    s_fox_last_pps = s_fox_cur_pkts;
    s_fox_cur_pkts = 0;

    for (int i = 0; i < CAM_MAX_TRACKS; i++) {
        cam_candidate_t *c = &s_tracks[i];
        if (!c->used) continue;

        /* Expire inactive transmitters after 45 s */
        if (now_ms > c->last_seen_ms && (now_ms - c->last_seen_ms) > 45000ULL) {
            c->used = false;
            continue;
        }

        c->last_pps = c->cur_sec_pkts;
        c->last_kbps = (uint16_t)(c->cur_sec_bytes / 1024U);
        c->cur_sec_pkts = 0;
        c->cur_sec_bytes = 0;

        /* Steady video-like stream check: >= 8 data pkts/s or >= 5 KB/s sustained */
        if (c->last_pps >= 8 || c->last_kbps >= 5) {
            if (c->steady_secs < 120) c->steady_secs++;
        } else if (c->steady_secs > 0) {
            c->steady_secs--;
        }

        int score = 0;
        if (c->cam_oui) score += 32;
        if (c->hidden_ssid) score += 18;
        if (c->steady_secs >= 3) score += 22;
        if (c->steady_secs >= 8) score += 18;
        if (c->last_kbps >= 20) score += 18;
        else if (c->last_kbps >= 6) score += 10;
        if (c->rssi_dbm >= -62) score += 8; /* Close-range emitter in same room */
        if (score > 100) score = 100;
        c->cam_score = (uint8_t)score;
    }

    xSemaphoreGive(s_mtx);
}

void cam_foxhunt_get_fox(foxhunt_state_t *out, uint64_t now_ms)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(20)) != pdTRUE) return;

    out->active = s_fox_active;
    memcpy(out->target_mac, s_fox_mac, 6);
    strncpy(out->label, s_fox_label, sizeof(out->label) - 1);
    out->rssi_dbm = s_fox_rssi;
    out->peak_rssi_dbm = s_fox_peak;
    out->pps = s_fox_last_pps;
    out->age_ms = (s_fox_last_ms > 0 && now_ms >= s_fox_last_ms)
                ? (uint32_t)(now_ms - s_fox_last_ms) : 99999U;
    out->target_idx = s_fox_idx;
    xSemaphoreGive(s_mtx);
}

void cam_foxhunt_get_snapshot(cam_foxhunt_snapshot_t *out, uint64_t now_ms)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    for (int i = 0; i < CAM_MAX_TRACKS; i++) {
        if (!s_tracks[i].used) continue;
        if (out->count < CAM_MAX_TRACKS) {
            out->cams[out->count++] = s_tracks[i];
            if (s_tracks[i].cam_score >= 50) out->suspect_count++;
            if (s_tracks[i].cam_score > out->top_cam_score) {
                out->top_cam_score = s_tracks[i].cam_score;
            }
        }
    }

    /* Sort descending by cam_score, then RSSI */
    for (uint8_t i = 0; i < out->count; i++) {
        for (uint8_t j = i + 1; j < out->count; j++) {
            bool swap = (out->cams[j].cam_score > out->cams[i].cam_score) ||
                        (out->cams[j].cam_score == out->cams[i].cam_score &&
                         out->cams[j].rssi_dbm > out->cams[i].rssi_dbm);
            if (swap) {
                cam_candidate_t tmp = out->cams[i];
                out->cams[i] = out->cams[j];
                out->cams[j] = tmp;
            }
        }
    }

    out->fox.active = s_fox_active;
    memcpy(out->fox.target_mac, s_fox_mac, 6);
    strncpy(out->fox.label, s_fox_label, sizeof(out->fox.label) - 1);
    out->fox.rssi_dbm = s_fox_rssi;
    out->fox.peak_rssi_dbm = s_fox_peak;
    out->fox.pps = s_fox_last_pps;
    out->fox.age_ms = (s_fox_last_ms > 0 && now_ms >= s_fox_last_ms)
                    ? (uint32_t)(now_ms - s_fox_last_ms) : 99999U;
    out->fox.target_idx = s_fox_idx;

    xSemaphoreGive(s_mtx);
}

void cam_foxhunt_set_target(const uint8_t mac[6], const char *label)
{
    if (!mac || !s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;

    s_fox_active = true;
    memcpy(s_fox_mac, mac, 6);
    snprintf(s_fox_label, sizeof(s_fox_label), "%s", (label && label[0]) ? label : "TARGET");
    s_fox_rssi = -95;
    s_fox_peak = -95;
    s_fox_cur_pkts = 0;
    s_fox_last_pps = 0;
    s_fox_last_ms = 0;

    /* Seed initial RSSI if already in tracks */
    for (int i = 0; i < CAM_MAX_TRACKS; i++) {
        if (s_tracks[i].used && memcmp(s_tracks[i].mac, mac, 6) == 0) {
            s_fox_rssi = s_tracks[i].rssi_dbm;
            s_fox_peak = s_tracks[i].peak_rssi_dbm;
            s_fox_last_ms = s_tracks[i].last_seen_ms;
            break;
        }
    }

    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "Foxhunt locked on %02X:%02X:%02X:%02X:%02X:%02X (%s)",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], s_fox_label);
}

void cam_foxhunt_cycle_target(void)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;

    /* Build sorted index of active candidates */
    int idxs[CAM_MAX_TRACKS];
    int n = 0;
    for (int i = 0; i < CAM_MAX_TRACKS; i++) {
        if (s_tracks[i].used) idxs[n++] = i;
    }
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (s_tracks[idxs[j]].cam_score > s_tracks[idxs[i]].cam_score ||
                (s_tracks[idxs[j]].cam_score == s_tracks[idxs[i]].cam_score &&
                 s_tracks[idxs[j]].rssi_dbm > s_tracks[idxs[i]].rssi_dbm)) {
                int tmp = idxs[i]; idxs[i] = idxs[j]; idxs[j] = tmp;
            }
        }
    }

    if (n == 0) {
        s_fox_active = false;
        xSemaphoreGive(s_mtx);
        return;
    }

    if (!s_fox_active) {
        s_fox_idx = 0;
    } else {
        s_fox_idx = (uint8_t)((s_fox_idx + 1) % n);
    }

    const cam_candidate_t *c = &s_tracks[idxs[s_fox_idx]];
    s_fox_active = true;
    memcpy(s_fox_mac, c->mac, 6);
    snprintf(s_fox_label, sizeof(s_fox_label), "%s", c->vendor[0] ? c->vendor : "Stream");
    s_fox_rssi = c->rssi_dbm;
    s_fox_peak = c->rssi_dbm;
    s_fox_cur_pkts = 0;
    s_fox_last_pps = c->last_pps;
    s_fox_last_ms = c->last_seen_ms;

    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "Foxhunt target #%u: %02X:%02X:%02X:%02X:%02X:%02X (%s %ddBm)",
             s_fox_idx + 1, s_fox_mac[0], s_fox_mac[1], s_fox_mac[2],
             s_fox_mac[3], s_fox_mac[4], s_fox_mac[5], s_fox_label, s_fox_rssi);
}

void cam_foxhunt_stop(void)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    s_fox_active = false;
    xSemaphoreGive(s_mtx);
}
