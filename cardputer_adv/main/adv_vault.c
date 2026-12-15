#include "adv_vault.h"
#include "adv_opsec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

static const char *TAG = "adv_vault";

static portMUX_TYPE s_spin = portMUX_INITIALIZER_UNLOCKED;
static vault_state_t s_v;
static volatile bool s_promisc_on = false;
static uint8_t s_hop_ch = 1;

/* Per-second accumulators written from promiscuous callback */
static volatile uint32_t s_acc_bcn = 0, s_acc_prb = 0, s_acc_dat = 0, s_acc_dea = 0;
static volatile uint16_t s_acc_ch[13];
static uint16_t s_dea_ring[5] = {0};
static int s_dea_ring_idx = 0;

/* Track SSID -> first-seen OUI to detect Evil-Twin clones */
typedef struct {
    char ssid[20];
    uint8_t oui[3];
    uint8_t mac[6];
} ssid_anchor_t;

#define MAX_SSID_ANCHORS 24
static ssid_anchor_t s_ssid_tbl[MAX_SSID_ANCHORS];
static uint8_t s_ssid_cnt = 0;

/* Room bug-sweep locked baseline MACs */
static uint64_t s_room_base[VAULT_MAX_BASE];
static uint8_t s_room_base_cnt = 0;

/* High-data burst tracker (top 8 MACs per second) */
typedef struct {
    uint8_t mac[6];
    int8_t rssi;
    uint8_t ch;
    uint16_t pkts;
} burst_rec_t;
static burst_rec_t s_bursts[8];

static uint64_t mac6_u64(const uint8_t m[6])
{
    return ((uint64_t)m[0] << 40) | ((uint64_t)m[1] << 32) | ((uint64_t)m[2] << 24) |
           ((uint64_t)m[3] << 16) | ((uint64_t)m[4] << 8)  | (uint64_t)m[5];
}

static void fmt_mac(const uint8_t m[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* Classify TSCM surveillance / spy-tech keywords & IEEE OUIs with per-signature confidence (1=LOW, 2=MED, 3=HIGH) */
static const char *match_tscm_signature(const char *ssid, const uint8_t mac[6],
                                        bool hidden, int8_t rssi, uint8_t *out_conf)
{
    uint8_t conf = 2;
    /* Hak5 Wi-Fi Pineapple OUI */
    if (mac[0] == 0x00 && mac[1] == 0x13 && mac[2] == 0x37) {
        if (out_conf) *out_conf = 3;
        return "HACK";
    }
    /* Sonos smart speakers (explicitly LISTENER/MIC, never ALPR) */
    if ((mac[0] == 0x00 && mac[1] == 0x0E && mac[2] == 0x58) ||
        (mac[0] == 0x5C && mac[1] == 0xAA && mac[2] == 0xFD) ||
        (mac[0] == 0x94 && mac[1] == 0x9F && mac[2] == 0x3E) ||
        (mac[0] == 0xB8 && mac[1] == 0xE9 && mac[2] == 0x37)) {
        if (out_conf) *out_conf = 2;
        return "MIC";
    }

    if (ssid && ssid[0]) {
        if (strcasestr(ssid, "flock") || strcasestr(ssid, "alpr") || strcasestr(ssid, "penguin") ||
            strcasestr(ssid, "pigvision") || strcasestr(ssid, "genetec") || strcasestr(ssid, "redflex")) {
            if (out_conf) *out_conf = 3;
            return "ALPR";
        }
        if (strcasestr(ssid, "axon") || strncasecmp(ssid, "AB2-", 4) == 0 ||
            strncasecmp(ssid, "AB3-", 4) == 0 || strncasecmp(ssid, "AB4-", 4) == 0 ||
            strcasestr(ssid, "bodycam") || strcasestr(ssid, "bodyworn") || strcasestr(ssid, "taser") ||
            strcasestr(ssid, "vievu") || strcasestr(ssid, "watchguard") || strcasestr(ssid, "zepcam")) {
            if (out_conf) *out_conf = 3;
            return "BODYCAM";
        }
        if (strcasestr(ssid, "plaud") || strcasestr(ssid, "voicerec")) {
            if (out_conf) *out_conf = 3;
            return "REC";
        }
        if (strcasestr(ssid, "ray-ban") || strcasestr(ssid, "spectacles")) {
            if (out_conf) *out_conf = 3;
            return "META";
        }
        if (strcasestr(ssid, "pineapple") || strcasestr(ssid, "karma") || strcasestr(ssid, "pwned") ||
            strcasestr(ssid, "pwnagotchi") || strcasestr(ssid, "ghostesp") || strcasestr(ssid, "wardrive")) {
            if (out_conf) *out_conf = 3;
            return "HACK";
        }
        if (strcasestr(ssid, "googlehome") || strcasestr(ssid, "sonos")) {
            if (out_conf) *out_conf = 2;
            return "MIC";
        }
        if (strcasestr(ssid, "wyze") || strcasestr(ssid, "hikvision") || strcasestr(ssid, "dahua") ||
            strcasestr(ssid, "reolink") || strcasestr(ssid, "blink") || strcasestr(ssid, "verkada") ||
            strcasestr(ssid, "insta360") || strcasestr(ssid, "ipc_") || strcasestr(ssid, "cam_")) {
            if (out_conf) *out_conf = 3;
            return "CAM";
        }
    }

    /* Dedicated camera / covert video vendor OUIs (HIGH confidence) */
    static const uint8_t hi_cam_ouis[][3] = {
        {0x2C,0xAA,0x8E}, {0x7C,0x78,0xB2}, {0xD0,0x3F,0x27}, /* Wyze */
        {0x28,0x57,0xBE}, {0x4C,0xBD,0x8F}, {0xBC,0xAD,0x28}, /* Hikvision */
        {0x3C,0xEF,0x8C}, {0xA0,0xBD,0x1D}, {0xE0,0x50,0x8B}, /* Dahua */
        {0xEC,0x71,0xDB}, {0xB4,0x6D,0x83}, {0xF4,0xB8,0x5E}, /* Reolink / Blink */
        {0x00,0x40,0x8C}, {0xAC,0xCC,0x8E}, {0x00,0x62,0x6E}, /* Axis / Foscam */
        {0x34,0x3E,0xA4}, {0x50,0xDC,0xE7}, {0x9C,0x3D,0xCF}, /* Ring / Arlo */
    };
    for (size_t i = 0; i < sizeof(hi_cam_ouis) / sizeof(hi_cam_ouis[0]); i++) {
        if (memcmp(mac, hi_cam_ouis[i], 3) == 0) {
            if (out_conf) *out_conf = 3;
            return hidden ? "HIDCAM" : "CAM";
        }
    }

    /* Generic IoT/MCU module OUIs (LOW confidence — avoids false alarms on dev boards!) */
    static const uint8_t lo_cam_ouis[][3] = {
        {0xD8,0x1F,0x12}, {0x10,0xD5,0x61}, {0x50,0x8A,0x06}, /* Tuya */
        {0x24,0x0A,0xC4}, {0xDC,0xDA,0x0C}, {0x58,0x8C,0x81}, /* Espressif */
    };
    for (size_t i = 0; i < sizeof(lo_cam_ouis) / sizeof(lo_cam_ouis[0]); i++) {
        if (memcmp(mac, lo_cam_ouis[i], 3) == 0) {
            if (out_conf) *out_conf = 1;
            return hidden ? "HIDCAM" : "CAM";
        }
    }
    if (hidden && rssi >= -54) {
        if (out_conf) *out_conf = conf;
        return "HIDHOT";
    }
    return NULL;
}

static void record_probe_locked(const char *ssid, const uint8_t mac[6], int8_t rssi, uint8_t ch)
{
    if (!ssid || !ssid[0]) return;
    for (uint8_t i = 0; i < s_v.probe_cnt; i++) {
        if (strcmp(s_v.probes[i].ssid, ssid) == 0) {
            s_v.probes[i].count++;
            s_v.probes[i].rssi = rssi;
            s_v.probes[i].ch = ch;
            return;
        }
    }
    uint8_t idx = (s_v.probe_cnt < VAULT_MAX_PROBES) ? s_v.probe_cnt++ : (VAULT_MAX_PROBES - 1);
    if (idx == VAULT_MAX_PROBES - 1 && s_v.probe_cnt == VAULT_MAX_PROBES) {
        memmove(&s_v.probes[0], &s_v.probes[1], sizeof(vault_probe_t) * (VAULT_MAX_PROBES - 1));
    }
    snprintf(s_v.probes[idx].ssid, sizeof(s_v.probes[idx].ssid), "%.19s", ssid);
    snprintf(s_v.probes[idx].mac_tail, sizeof(s_v.probes[idx].mac_tail), "%02X:%02X:%02X", mac[3], mac[4], mac[5]);
    s_v.probes[idx].rssi = rssi;
    s_v.probes[idx].ch = ch;
    s_v.probes[idx].count = 1;
}

static void record_evil_twin_check_locked(const char *ssid, const uint8_t bssid[6])
{
    if (!ssid || !ssid[0]) return;
    for (uint8_t i = 0; i < s_ssid_cnt; i++) {
        if (strcmp(s_ssid_tbl[i].ssid, ssid) == 0) {
            /* Same SSID from a completely different vendor OUI -> strong Evil-Twin indicator */
            if (memcmp(s_ssid_tbl[i].oui, bssid, 3) != 0) {
                s_v.evil_twin_alert = true;
                snprintf(s_v.evil_ssid, sizeof(s_v.evil_ssid), "%.19s", ssid);
            }
            return;
        }
    }
    if (s_ssid_cnt < MAX_SSID_ANCHORS) {
        snprintf(s_ssid_tbl[s_ssid_cnt].ssid, sizeof(s_ssid_tbl[s_ssid_cnt].ssid), "%.19s", ssid);
        memcpy(s_ssid_tbl[s_ssid_cnt].oui, bssid, 3);
        memcpy(s_ssid_tbl[s_ssid_cnt].mac, bssid, 6);
        s_ssid_cnt++;
    }
}

static void promisc_rx_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!buf || !s_promisc_on) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    const uint8_t *p = pkt->payload;
    int len = pkt->rx_ctrl.sig_len;
    if (len < 24) return;

    uint8_t ch = pkt->rx_ctrl.channel;
    int8_t rssi = (int8_t)pkt->rx_ctrl.rssi;
    uint8_t fc0 = p[0];
    uint8_t ftype = (fc0 >> 2) & 0x03;
    uint8_t fsub  = (fc0 >> 4) & 0x0F;

    portENTER_CRITICAL(&s_spin);
    if (ch >= 1 && ch <= 13) s_acc_ch[ch - 1]++;

    if (ftype == 0) { /* Management */
        if (fsub == 0x0C || fsub == 0x0A) { /* Deauth / Disassoc */
            s_acc_dea++;
            s_v.deauth_total++;
            fmt_mac(p + 10, s_v.attacker_mac);
            s_v.attacker_ch = ch;
        } else if (fsub == 0x08) { /* Beacon */
            s_acc_bcn++;
            /* Beacon fixed params = 12 bytes after 24-byte header -> IE starts at offset 36 */
            if (len > 38 && p[36] == 0) {
                uint8_t slen = p[37];
                if (slen > 0 && slen < 20 && (38 + slen) <= len) {
                    char ssid[20];
                    memcpy(ssid, p + 38, slen);
                    ssid[slen] = '\0';
                    record_evil_twin_check_locked(ssid, p + 16);
                }
            }
        } else if (fsub == 0x04) { /* Probe Request */
            s_acc_prb++;
            /* Probe Req IEs start at offset 24 */
            if (len > 26 && p[24] == 0) {
                uint8_t slen = p[25];
                if (slen > 0 && slen < 20 && (26 + slen) <= len) {
                    char ssid[20];
                    memcpy(ssid, p + 26, slen);
                    ssid[slen] = '\0';
                    record_probe_locked(ssid, p + 10, rssi, ch);
                }
            }
        }
    } else if (ftype == 2) { /* Data */
        s_acc_dat++;
        const uint8_t *src = p + 10;
        for (int i = 0; i < 8; i++) {
            if (s_bursts[i].pkts == 0 || memcmp(s_bursts[i].mac, src, 6) == 0) {
                memcpy(s_bursts[i].mac, src, 6);
                s_bursts[i].rssi = rssi;
                s_bursts[i].ch = ch;
                s_bursts[i].pkts++;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&s_spin);
}

void adv_vault_set_active(bool on)
{
    if (on == s_promisc_on) return;
    if (on) {
        esp_wifi_scan_stop();
        wifi_promiscuous_filter_t filt = {
            .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA,
        };
        esp_wifi_set_promiscuous_filter(&filt);
        esp_wifi_set_promiscuous_rx_cb(promisc_rx_cb);
        esp_wifi_set_promiscuous(true);
        esp_wifi_set_channel(s_hop_ch, WIFI_SECOND_CHAN_NONE);
        s_promisc_on = true;
        portENTER_CRITICAL(&s_spin);
        s_v.active = true;
        s_v.cur_ch = s_hop_ch;
        portEXIT_CRITICAL(&s_spin);
        ESP_LOGI(TAG, "TSCM Vault passive promiscuous IDS ACTIVE");
    } else {
        s_promisc_on = false;
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(NULL);
        portENTER_CRITICAL(&s_spin);
        s_v.active = false;
        portEXIT_CRITICAL(&s_spin);
        ESP_LOGI(TAG, "TSCM Vault promiscuous IDS stopped");
    }
}

bool adv_vault_is_active(void)
{
    return s_promisc_on;
}

void adv_vault_hop_tick(void)
{
    if (!s_promisc_on) return;
    s_hop_ch = (uint8_t)((s_hop_ch % 13) + 1);
    esp_wifi_set_channel(s_hop_ch, WIFI_SECOND_CHAN_NONE);
    portENTER_CRITICAL(&s_spin);
    s_v.cur_ch = s_hop_ch;
    portEXIT_CRITICAL(&s_spin);
}

bool adv_vault_step_1hz(const gw_state_t *gw)
{
    bool prev_deauth = s_v.deauth_alert;
    bool prev_twin   = s_v.evil_twin_alert;

    burst_rec_t bursts_copy[8];
    portENTER_CRITICAL(&s_spin);
    uint16_t dea = (uint16_t)s_acc_dea;
    s_v.bcn_pps = (uint16_t)s_acc_bcn;
    s_v.prb_pps = (uint16_t)s_acc_prb;
    s_v.dat_pps = (uint16_t)s_acc_dat;
    s_v.dea_pps = dea;
    s_acc_bcn = s_acc_prb = s_acc_dat = s_acc_dea = 0;

    for (int i = 0; i < 13; i++) {
        /* Smooth decay for readable 13-ch bars */
        uint16_t cur = s_acc_ch[i];
        s_acc_ch[i] = 0;
        s_v.ch_pkts[i] = (uint16_t)((s_v.ch_pkts[i] + cur * 2) / 3);
        if (cur > s_v.ch_pkts[i]) s_v.ch_pkts[i] = cur;
    }

    memcpy(bursts_copy, s_bursts, sizeof(bursts_copy));
    memset(s_bursts, 0, sizeof(s_bursts));
    portEXIT_CRITICAL(&s_spin);

    /* Rolling 5-second Deauth / Disassoc flood window */
    s_dea_ring[s_dea_ring_idx] = dea;
    s_dea_ring_idx = (s_dea_ring_idx + 1) % 5;
    uint16_t sum5 = 0;
    for (int i = 0; i < 5; i++) sum5 += s_dea_ring[i];
    s_v.deauth_5s = sum5;
    s_v.deauth_alert = (sum5 >= 6);
    s_v.flood_alert  = ((s_v.bcn_pps + s_v.prb_pps) >= 85);

    /* Build TSCM Watchlist hits from known emitters + live high-DATA burst TX */
    uint8_t tcnt = 0;
    if (gw) {
        for (uint8_t i = 0; i < gw->emitter_cnt && tcnt < VAULT_MAX_HITS; i++) {
            const gw_emitter_t *em = &gw->emitters[i];
            if (adv_opsec_is_ignored(em->mac)) continue;
            uint8_t conf = 2;
            const char *tag = match_tscm_signature(em->label, em->mac, em->hidden, em->rssi, &conf);
            if (!tag) continue;
            vault_hit_t *h = &s_v.tscm_hits[tcnt++];
            snprintf(h->tag, sizeof(h->tag), "%s", tag);
            snprintf(h->label, sizeof(h->label), "%s", em->label);
            snprintf(h->mac_str, sizeof(h->mac_str), "%s", em->mac_str);
            h->ch = em->channel;
            h->rssi = em->rssi;
            h->pps = em->pps;
            h->conf = conf;
        }
    }
    for (int i = 0; i < 8 && tcnt < VAULT_MAX_HITS; i++) {
        if (bursts_copy[i].pkts >= 25) {
            vault_hit_t *h = &s_v.tscm_hits[tcnt++];
            snprintf(h->tag, sizeof(h->tag), "BURST");
            fmt_mac(bursts_copy[i].mac, h->mac_str);
            snprintf(h->label, sizeof(h->label), "TX %02X:%02X:%02X",
                     bursts_copy[i].mac[3], bursts_copy[i].mac[4], bursts_copy[i].mac[5]);
            h->ch = bursts_copy[i].ch;
            h->rssi = bursts_copy[i].rssi;
            h->pps = bursts_copy[i].pkts;
            h->conf = 3;
        }
    }
    /* Sort TSCM hits by confidence desc, then RSSI desc */
    for (uint8_t i = 0; i < tcnt; i++) {
        for (uint8_t j = i + 1; j < tcnt; j++) {
            if (s_v.tscm_hits[j].conf > s_v.tscm_hits[i].conf ||
                (s_v.tscm_hits[j].conf == s_v.tscm_hits[i].conf &&
                 s_v.tscm_hits[j].rssi > s_v.tscm_hits[i].rssi)) {
                vault_hit_t tmp = s_v.tscm_hits[i];
                s_v.tscm_hits[i] = s_v.tscm_hits[j];
                s_v.tscm_hits[j] = tmp;
            }
        }
    }
    s_v.tscm_cnt = tcnt;

    /* Update Room Bug Sweep Delta */
    uint8_t scnt = 0;
    if (s_v.room_locked && gw) {
        for (uint8_t i = 0; i < gw->emitter_cnt && scnt < VAULT_MAX_HITS; i++) {
            const gw_emitter_t *em = &gw->emitters[i];
            uint64_t id = mac6_u64(em->mac);
            bool in_base = false;
            for (uint8_t b = 0; b < s_room_base_cnt; b++) {
                if (s_room_base[b] == id) { in_base = true; break; }
            }
            bool is_hot = (em->rssi >= -52);
            if (!in_base || is_hot) {
                vault_hit_t *h = &s_v.sweep_hits[scnt++];
                snprintf(h->tag, sizeof(h->tag), !in_base ? "NEW" : "HOT");
                snprintf(h->label, sizeof(h->label), "%s", em->label);
                snprintf(h->mac_str, sizeof(h->mac_str), "%s", em->mac_str);
                h->ch = em->channel;
                h->rssi = em->rssi;
                h->pps = em->pps;
            }
        }
    }
    s_v.sweep_cnt = scnt;
    s_v.room_base_cnt = s_room_base_cnt;

    return (s_v.deauth_alert && !prev_deauth) || (s_v.evil_twin_alert && !prev_twin);
}

void adv_vault_get_snapshot(vault_state_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_spin);
    *out = s_v;
    portEXIT_CRITICAL(&s_spin);
}

void adv_vault_lock_room(const gw_state_t *gw)
{
    if (!gw) return;
    s_room_base_cnt = 0;
    for (uint8_t i = 0; i < gw->emitter_cnt && s_room_base_cnt < VAULT_MAX_BASE; i++) {
        s_room_base[s_room_base_cnt++] = mac6_u64(gw->emitters[i].mac);
    }
    portENTER_CRITICAL(&s_spin);
    s_v.room_locked = true;
    s_v.room_base_cnt = s_room_base_cnt;
    s_v.sweep_cnt = 0;
    portEXIT_CRITICAL(&s_spin);
}

void adv_vault_clear_ids(void)
{
    portENTER_CRITICAL(&s_spin);
    s_v.deauth_total = 0;
    s_v.deauth_5s = 0;
    s_v.deauth_alert = false;
    s_v.evil_twin_alert = false;
    s_v.flood_alert = false;
    s_v.attacker_mac[0] = '\0';
    s_v.evil_ssid[0] = '\0';
    s_v.probe_cnt = 0;
    s_ssid_cnt = 0;
    memset(s_dea_ring, 0, sizeof(s_dea_ring));
    portEXIT_CRITICAL(&s_spin);
}
