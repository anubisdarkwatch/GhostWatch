#include "rf_scanner.h"

#include <math.h>
#include <string.h>

float rf_anchor_jaccard(const uint64_t *set_a, uint8_t count_a,
                        const uint64_t *set_b, uint8_t count_b,
                        uint8_t *out_shared)
{
    uint8_t shared = 0;
    for (uint8_t i = 0; i < count_a; i++) {
        for (uint8_t j = 0; j < count_b; j++) {
            if (set_a[i] == set_b[j]) {
                shared++;
                break;
            }
        }
    }
    if (out_shared) {
        *out_shared = shared;
    }
    uint16_t union_cnt = (uint16_t)count_a + (uint16_t)count_b - (uint16_t)shared;
    if (union_cnt == 0) {
        return 1.0f;
    }
    return (float)shared / (float)union_cnt;
}

#ifdef ESP_PLATFORM

#include "board_config.h"
#include "cam_foxhunt.h"
#include "csi_radar.h"
#include "drone_rid.h"
#include "shadow_detector.h"
#include "spoof_sim.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_event.h"
#include "esp_ieee802154.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

static const char *TAG = "rf_scan";

static SemaphoreHandle_t s_rf_mutex = NULL;
static SemaphoreHandle_t s_ed_sem = NULL;
static volatile int8_t   s_last_ed_dbm = -95;
static bool              s_softap_enabled = false;
static bool              s_i154_ready = false;
static rf_snapshot_t     s_state;

/* Ring queue for 802.15.4 frames received in ISR */
typedef struct {
    uint16_t pan_id;
    uint16_t src_short;
    uint8_t  channel;
    int8_t   rssi;
} i154_evt_t;

#define I154_Q_LEN 16
static volatile i154_evt_t s_i154_q[I154_Q_LEN];
static volatile uint8_t s_i154_head = 0;
static volatile uint8_t s_i154_tail = 0;

static uint64_t now_ms_u64(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static uint64_t bssid_to_u64(const uint8_t mac[6])
{
    return ((uint64_t)mac[0] << 40) |
           ((uint64_t)mac[1] << 32) |
           ((uint64_t)mac[2] << 24) |
           ((uint64_t)mac[3] << 16) |
           ((uint64_t)mac[4] << 8)  |
           ((uint64_t)mac[5]);
}

static void upsert_anchor_locked(uint64_t id, uint8_t type, uint8_t ch, int8_t rssi, bool is_he, uint64_t now)
{
    /* Update existing */
    for (uint8_t i = 0; i < s_state.anchor_count; i++) {
        if (s_state.anchors[i].id == id && s_state.anchors[i].type == type) {
            rf_anchor_t *a = &s_state.anchors[i];
            a->rssi_dbm = (int8_t)((a->rssi_dbm * 3 + rssi) / 4);
            a->channel = ch;
            if (is_he) a->is_wifi6_he = true;
            a->seen_count++;
            a->last_seen_ms = now;
            return;
        }
    }

    /* Insert or evict weakest/oldest */
    uint8_t slot = s_state.anchor_count;
    if (slot >= RF_MAX_ANCHORS) {
        slot = 0;
        uint64_t oldest = s_state.anchors[0].last_seen_ms;
        for (uint8_t i = 1; i < RF_MAX_ANCHORS; i++) {
            if (s_state.anchors[i].last_seen_ms < oldest) {
                oldest = s_state.anchors[i].last_seen_ms;
                slot = i;
            }
        }
    } else {
        s_state.anchor_count++;
    }

    rf_anchor_t *a = &s_state.anchors[slot];
    a->id = id;
    a->type = type;
    a->channel = ch;
    a->rssi_dbm = rssi;
    a->is_wifi6_he = is_he;
    a->seen_count = 1;
    a->last_seen_ms = now;
}

static void prune_and_recount_locked(uint64_t now)
{
    uint8_t w = 0;
    s_state.wifi_count = 0;
    s_state.wifi6_count = 0;
    s_state.ieee154_count = 0;
    s_state.ble_count = 0;

    for (uint8_t i = 0; i < s_state.anchor_count; i++) {
        if (now >= s_state.anchors[i].last_seen_ms &&
            (now - s_state.anchors[i].last_seen_ms) <= RF_ANCHOR_STALE_MS) {
            if (w != i) {
                s_state.anchors[w] = s_state.anchors[i];
            }
            if (s_state.anchors[w].type == RF_ANCHOR_WIFI_BSSID) {
                s_state.wifi_count++;
                if (s_state.anchors[w].is_wifi6_he) s_state.wifi6_count++;
            } else if (s_state.anchors[w].type == RF_ANCHOR_IEEE154_PAN) {
                s_state.ieee154_count++;
            } else if (s_state.anchors[w].type == RF_ANCHOR_BLE_STATIC) {
                s_state.ble_count++;
            }
            w++;
        }
    }
    s_state.anchor_count = w;
}

/* Parse Wi-Fi beacon/probe-resp IEs for Wi-Fi 6 HE, hidden SSID, and ASTM F3411 Drone Remote ID */
static bool parse_beacon_ies(const uint8_t *payload, size_t len, const uint8_t mac[6],
                             int8_t rssi, uint64_t now, bool *out_hidden)
{
    bool is_he = false;
    bool hidden = false;
    if (len < 38) {
        if (out_hidden) *out_hidden = false;
        return false;
    }
    size_t pos = 36;
    while (pos + 2 <= len) {
        uint8_t id = payload[pos];
        uint8_t elen = payload[pos + 1];
        if (pos + 2 + elen > len) break;
        const uint8_t *v = &payload[pos + 2];
        if (id == 0) {
            if (elen == 0 || v[0] == '\0') hidden = true;
        } else if (id == 255 && elen >= 1 && v[0] == 35) {
            is_he = true;
        } else if (id == 221 && elen >= 30 &&
                   v[0] == 0xFA && v[1] == 0x0B && v[2] == 0xBC && v[3] == 0x0D) {
            /* Wi-Fi Beacon ASTM F3411 Drone Remote ID: OUI FA:0B:BC + Type 0x0D + Counter + 25B+ ODID */
            drone_rid_feed_odid(mac, &v[5], (size_t)(elen - 5), rssi, 2, now);
        }
        pos += 2 + elen;
    }
    if (out_hidden) *out_hidden = hidden;
    return is_he;
}

/* Hash Probe Request IE structure (HT/VHT/HE/ExtCap/Vendor) so MAC randomization still clusters */
static uint32_t fingerprint_probe_ies(const uint8_t *payload, size_t len)
{
    uint32_t h = 2166136261U;
    size_t pos = 24; /* Probe request IEs start immediately after 24-byte 802.11 mgmt header */
    while (pos + 2 <= len) {
        uint8_t id = payload[pos];
        uint8_t elen = payload[pos + 1];
        if (pos + 2 + elen > len) break;
        /* Skip SSID (0) & DS Param (3); hash capability/order tags that persist across MAC rotation */
        if (id != 0 && id != 3) {
            h ^= id;
            h *= 16777619U;
            h ^= elen;
            h *= 16777619U;
            if (id == 45 || id == 127 || id == 191 || id == 255) {
                for (uint8_t i = 0; i < elen && i < 8; i++) {
                    h ^= payload[pos + 2 + i];
                    h *= 16777619U;
                }
            }
        }
        pos += 2 + elen;
    }
    return h;
}

static void wifi_promisc_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!buf) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    const uint8_t *p = pkt->payload;
    uint32_t len = pkt->rx_ctrl.sig_len;
    if (len < 24) return;

    uint64_t now = now_ms_u64();
    int8_t rssi = (int8_t)pkt->rx_ctrl.rssi;
    uint8_t ch = (uint8_t)pkt->rx_ctrl.channel;

    /* DATA frames -> Hidden streaming camera detector + Foxhunt Geiger RSSI */
    if (type == WIFI_PKT_DATA) {
        const uint8_t *tx_mac = &p[10]; /* 802.11 Addr2 (Transmitter Address) */
        uint16_t plen = (len > 4096U) ? 4096U : (uint16_t)len;
        cam_foxhunt_observe_wifi(tx_mac, rssi, ch, plen, true, false, now);
        return;
    }

    if (type != WIFI_PKT_MGMT) return;

    uint8_t fc0 = p[0];
    uint8_t subtype = (fc0 >> 4) & 0x0F;

    /* Probe Request (4) -> Kinematic RF Shadow detector (even with randomized MACs!) */
    if (subtype == 4) {
        const uint8_t *src_mac = &p[10];
        cam_foxhunt_observe_wifi(src_mac, rssi, ch, (uint16_t)len, false, false, now);
        if (rssi >= -80) {
            uint32_t ie_hash = fingerprint_probe_ies(p, len);
            uint64_t fp_id = (0x50B0000000000000ULL) | (uint64_t)ie_hash;
            shadow_detector_observe(fp_id, SHADOW_KIND_WIFI_PROBE, src_mac, rssi, now);
        }
        return;
    }

    /* Beacon (8) or Probe Response (5) */
    if (subtype != 8 && subtype != 5) return;

    const uint8_t *bssid = &p[16];
    bool is_hidden = false;
    bool is_he = parse_beacon_ies(p, len, bssid, rssi, now, &is_hidden);
    cam_foxhunt_observe_wifi(bssid, rssi, ch, (uint16_t)len, false, is_hidden, now);

    /* Ignore locally administered / randomized MACs (bit 1 of byte 0) for anchor stability */
    if (bssid[0] & 0x02) return;

    uint64_t id = bssid_to_u64(bssid);
    if (s_rf_mutex && xSemaphoreTake(s_rf_mutex, 0) == pdTRUE) {
        s_state.wifi_frames++;
        upsert_anchor_locked(id, RF_ANCHOR_WIFI_BSSID, ch, rssi, is_he, now);
        xSemaphoreGive(s_rf_mutex);
    }
}

/* IEEE 802.15.4 ISR callbacks */
static void IRAM_ATTR i154_ed_done_cb(int8_t power)
{
    s_last_ed_dbm = power;
    BaseType_t woken = pdFALSE;
    if (s_ed_sem) {
        xSemaphoreGiveFromISR(s_ed_sem, &woken);
        if (woken) portYIELD_FROM_ISR();
    }
}

static void IRAM_ATTR i154_rx_done_cb(uint8_t *frame, esp_ieee802154_frame_info_t *info)
{
    if (frame && info) {
        uint8_t flen = frame[0];
        if (flen >= 7) {
            uint16_t fcf = (uint16_t)frame[1] | ((uint16_t)frame[2] << 8);
            uint8_t dst_mode = (fcf >> 10) & 0x03;
            uint8_t src_mode = (fcf >> 14) & 0x03;
            uint16_t pan_id = 0;
            uint16_t src_short = 0;

            /* Basic IEEE 802.15.4 header parse: frame[1..2]=FCF, frame[3]=Seq, frame[4..]=Addr */
            uint8_t idx = 4;
            if (dst_mode == 2 && idx + 4 <= flen) {
                pan_id = (uint16_t)frame[idx] | ((uint16_t)frame[idx + 1] << 8);
                idx += 4;
            } else if (dst_mode == 3 && idx + 10 <= flen) {
                pan_id = (uint16_t)frame[idx] | ((uint16_t)frame[idx + 1] << 8);
                idx += 10;
            }
            if (src_mode == 2 && idx + 2 <= flen) {
                bool pan_comp = (fcf & (1U << 6)) != 0;
                if (!pan_comp && idx + 4 <= flen) {
                    if (pan_id == 0) {
                        pan_id = (uint16_t)frame[idx] | ((uint16_t)frame[idx + 1] << 8);
                    }
                    idx += 2;
                }
                src_short = (uint16_t)frame[idx] | ((uint16_t)frame[idx + 1] << 8);
            }

            if (pan_id != 0 && pan_id != 0xFFFF) {
                uint8_t next = (uint8_t)((s_i154_head + 1) % I154_Q_LEN);
                if (next != s_i154_tail) {
                    s_i154_q[s_i154_head].pan_id = pan_id;
                    s_i154_q[s_i154_head].src_short = src_short;
                    s_i154_q[s_i154_head].channel = info->channel;
                    s_i154_q[s_i154_head].rssi = info->rssi;
                    s_i154_head = next;
                }
            }
        }
        esp_ieee802154_receive_handle_done(frame);
    }
}

static void drain_i154_queue(uint64_t now)
{
    while (s_i154_tail != s_i154_head) {
        i154_evt_t e = s_i154_q[s_i154_tail];
        s_i154_tail = (uint8_t)((s_i154_tail + 1) % I154_Q_LEN);

        /* Canonical ID distinguishes 802.15.4 PAN anchors from 48-bit Wi-Fi BSSIDs */
        uint64_t id = (0x1540000000000000ULL) | ((uint64_t)e.pan_id << 16) | e.src_short;
        if (xSemaphoreTake(s_rf_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            s_state.ieee154_frames++;
            upsert_anchor_locked(id, RF_ANCHOR_IEEE154_PAN, e.channel, e.rssi, false, now);
            xSemaphoreGive(s_rf_mutex);
        }
    }
}

/* Background task: sweeps 16-ch IEEE 802.15.4 ED + Zigbee/Thread sniff + passive Wi-Fi scan */
static void rf_sweep_task(void *arg)
{
    (void)arg;
    static const uint8_t zigbee_hot_ch[] = {11, 15, 20, 25, 26};
    uint32_t loop_cnt = 0;

    /* Initial baseline values */
    for (int i = 0; i < RF_ED_CHANNELS; i++) {
        s_state.ed_dbm[i] = -94;
        s_state.ed_baseline_dbm[i] = -94.0f;
    }

    while (1) {
        loop_cnt++;
        int8_t ed_sample[RF_ED_CHANNELS];
        int8_t sim_boost = spoof_sim_ed_noise_boost_db();

        /* 1. 16-channel IEEE 802.15.4 Energy Detection sweep (ch 11..26) */
        if (s_i154_ready) {
            for (uint8_t ch = 11; ch <= 26; ch++) {
                esp_ieee802154_set_channel(ch);
                xSemaphoreTake(s_ed_sem, 0); /* clear stale */
                if (esp_ieee802154_energy_detect(250) == ESP_OK) {
                    if (xSemaphoreTake(s_ed_sem, pdMS_TO_TICKS(45)) == pdTRUE) {
                        int val = (int)s_last_ed_dbm + (int)sim_boost;
                        if (val > -10) val = -10;
                        if (val < -105) val = -105;
                        ed_sample[ch - 11] = (int8_t)val;
                    } else {
                        ed_sample[ch - 11] = s_state.ed_dbm[ch - 11];
                    }
                } else {
                    ed_sample[ch - 11] = s_state.ed_dbm[ch - 11];
                }
            }

            /* 2. Short promiscuous listen on top Zigbee/Thread/Matter channels */
            uint8_t hot_ch = zigbee_hot_ch[loop_cnt % sizeof(zigbee_hot_ch)];
            esp_ieee802154_set_channel(hot_ch);
            esp_ieee802154_set_promiscuous(true);
            if (esp_ieee802154_receive() == ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(35));
            }
            esp_ieee802154_sleep();
        } else {
            for (int i = 0; i < RF_ED_CHANNELS; i++) {
                ed_sample[i] = (int8_t)(-94 + sim_boost);
            }
        }

        uint64_t now = now_ms_u64();
        drain_i154_queue(now);

        /* 3. Update ED baseline & jamming delta metrics */
        const ghostwatch_config_t *cfg = board_config_get();
        if (xSemaphoreTake(s_rf_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_state.ed_sweeps++;
            float sum_delta = 0.0f;
            int8_t peak = -120;
            uint8_t elevated = 0;

            for (int i = 0; i < RF_ED_CHANNELS; i++) {
                s_state.ed_dbm[i] = ed_sample[i];
                if (ed_sample[i] > peak) peak = ed_sample[i];

                if (s_state.ed_sweeps <= 4) {
                    /* Fast warmup of adaptive baseline */
                    s_state.ed_baseline_dbm[i] = (s_state.ed_sweeps == 1)
                        ? (float)ed_sample[i]
                        : (s_state.ed_baseline_dbm[i] * 0.5f + (float)ed_sample[i] * 0.5f);
                } else {
                    float delta = (float)ed_sample[i] - s_state.ed_baseline_dbm[i];
                    sum_delta += delta;
                    if (delta >= (float)cfg->jam_delta_db) {
                        elevated++;
                    }
                    /* Only slowly adapt baseline when channel is NOT surging */
                    if (delta < 8.0f) {
                        s_state.ed_baseline_dbm[i] = s_state.ed_baseline_dbm[i] * 0.96f
                                                   + (float)ed_sample[i] * 0.04f;
                    }
                }
            }

            if (s_state.ed_sweeps >= 4) {
                s_state.ed_baseline_ready = true;
            }
            s_state.ed_peak_dbm = peak;
            s_state.ed_elevated_channels = elevated;
            s_state.ed_mean_delta_db = sum_delta / (float)RF_ED_CHANNELS;
            prune_and_recount_locked(now);
            xSemaphoreGive(s_rf_mutex);
        }

        /* 4. Every ~10 seconds run a passive multi-channel Wi-Fi scan so we capture
         * all 13 channels even while SoftAP stays parked on its home channel.
         * Skip channel hopping when CSI Perimeter Sentry is armed so CSI stays uninterrupted! */
        if ((loop_cnt % 5) == 1 && !csi_radar_hold_channel()) {
            wifi_scan_config_t scan_cfg = {
                .ssid = NULL,
                .bssid = NULL,
                .channel = 0,
                .show_hidden = true,
                .scan_type = WIFI_SCAN_TYPE_PASSIVE,
                .scan_time.passive = 0, /* Use ESP-IDF default passive scan time for BLE coex */
            };
            if (esp_wifi_scan_start(&scan_cfg, true) == ESP_OK) {
                uint16_t ap_num = 32;
                static wifi_ap_record_t recs[32];
                if (esp_wifi_scan_get_ap_records(&ap_num, recs) == ESP_OK) {
                    uint64_t t = now_ms_u64();
                    if (xSemaphoreTake(s_rf_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                        for (uint16_t i = 0; i < ap_num; i++) {
                            if (recs[i].bssid[0] & 0x02) continue;
                            bool he = (recs[i].phy_11ax != 0);
                            upsert_anchor_locked(bssid_to_u64(recs[i].bssid),
                                                 RF_ANCHOR_WIFI_BSSID,
                                                 recs[i].primary,
                                                 recs[i].rssi,
                                                 he,
                                                 t);
                        }
                        prune_and_recount_locked(t);
                        xSemaphoreGive(s_rf_mutex);
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1800));
    }
}

static esp_err_t apply_wifi_mode(bool enable_ap)
{
    const ghostwatch_config_t *cfg = board_config_get();
    s_softap_enabled = enable_ap;

    if (enable_ap) {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
        wifi_config_t ap_cfg;
        memset(&ap_cfg, 0, sizeof(ap_cfg));
        strncpy((char *)ap_cfg.ap.ssid, cfg->ap_ssid, sizeof(ap_cfg.ap.ssid) - 1);
        ap_cfg.ap.ssid_len = strlen(cfg->ap_ssid);
        ap_cfg.ap.channel = CONFIG_GHOSTWATCH_AP_CHANNEL;
        ap_cfg.ap.max_connection = 4;
        if (strlen(cfg->ap_pass) >= 8) {
            strncpy((char *)ap_cfg.ap.password, cfg->ap_pass, sizeof(ap_cfg.ap.password) - 1);
            ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
        } else {
            ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
        }
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    }
    return ESP_OK;
}

esp_err_t rf_scanner_init(bool start_softap)
{
    memset(&s_state, 0, sizeof(s_state));
    s_rf_mutex = xSemaphoreCreateMutex();
    s_ed_sem = xSemaphoreCreateBinary();
    if (!s_rf_mutex || !s_ed_sem) return ESP_ERR_NO_MEM;

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t ev = esp_event_loop_create_default();
    if (ev != ESP_OK && ev != ESP_ERR_INVALID_STATE) {
        return ev;
    }

    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(apply_wifi_mode(start_softap));
    ESP_ERROR_CHECK(esp_wifi_start());

    /* Promiscuous MGMT + DATA capture for Wi-Fi 6 HE, hidden cams & RSSI Foxhunt */
    wifi_promiscuous_filter_t filt = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA
    };
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(wifi_promisc_cb);
    esp_wifi_set_promiscuous(true);

    /* Register IEEE 802.15.4 callbacks BEFORE enabling subsystem (non-fatal if coex busy) */
    esp_ieee802154_event_cb_list_t cbs = {
        .rx_done_cb = i154_rx_done_cb,
        .ed_done_cb = i154_ed_done_cb,
    };
    if (esp_ieee802154_event_callback_list_register(cbs) == ESP_OK &&
        esp_ieee802154_enable() == ESP_OK) {
        esp_ieee802154_set_rx_when_idle(false);
        esp_ieee802154_sleep();
        s_i154_ready = true;
    } else {
        ESP_LOGW(TAG, "IEEE 802.15.4 init failed; continuing with Wi-Fi 6 scanner + SoftAP");
    }

    xTaskCreate(rf_sweep_task, "rf_sweep", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "Tri-radio RF scanner active (Wi-Fi 6 + 802.15.4=%s, SoftAP=%s)",
             s_i154_ready ? "ON" : "OFF", start_softap ? "ON" : "OFF");
    return ESP_OK;
}

esp_err_t rf_scanner_set_softap(bool enable)
{
    esp_err_t err = apply_wifi_mode(enable);
    ESP_LOGI(TAG, "SoftAP %s", enable ? "ENABLED" : "DISABLED");
    return err;
}

bool rf_scanner_is_softap_enabled(void)
{
    return s_softap_enabled;
}

void rf_scanner_get_snapshot(rf_snapshot_t *out)
{
    if (!out) return;
    if (s_rf_mutex && xSemaphoreTake(s_rf_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        prune_and_recount_locked(now_ms_u64());
        *out = s_state;
        xSemaphoreGive(s_rf_mutex);
    } else {
        memset(out, 0, sizeof(*out));
    }
}

void rf_scanner_ingest_ble_anchor(uint64_t id, int8_t rssi_dbm, uint64_t now_ms)
{
    if (s_rf_mutex && xSemaphoreTake(s_rf_mutex, 0) == pdTRUE) {
        upsert_anchor_locked(id, RF_ANCHOR_BLE_STATIC, 0, rssi_dbm, false, now_ms);
        xSemaphoreGive(s_rf_mutex);
    }
}

#endif /* ESP_PLATFORM */
