/*
 * GhostWatch ESP32-C6 Wi-Fi 6 CSI Passive Motion Radar & Perimeter Sentry
 *
 * Upgraded with multi-transmitter fusion (top 4 busiest sources), per-target
 * tone-layout locking (eliminating mixed-bandwidth false spikes), lock-free
 * IRAM ring queue with 20ms per-target rate capping, progressive C6 CSI config
 * probing, 15s Median/MAD empty-room calibration, voting hysteresis, and a 15s
 * human presence latch — inspired by SquachWatch-CYD & ESP32Marauder (MIT).
 */
#include "csi_radar.h"

#include <math.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_logger.h"

static const char *TAG = "csi_radar";

/* Tunables sized for ESP32-C6 alongside Wi-Fi 6 + NimBLE + 802.15.4 + HTTP */
#define CSI_QUEUE_SIZE     32
#define CSI_MAX_BYTES      256
#define CSI_SOURCE_SLOTS   16
#define CSI_LAYOUT_SLOTS   4
#define CSI_RANK_MS        2000U
#define CSI_EVICT_MS       10000U
#define CSI_MIN_GAP_MS     20U      /* Max 50 Hz per target (protects C6 soft-float CPU) */
#define CSI_CAL_MS         15000U   /* 15s empty-room MAD calibration */
#define CSI_WINDOW_MS      1000U
#define CSI_HOLD_MS        15000U   /* 15s human presence latch */

typedef struct {
    uint16_t len;
    int8_t   rssi;
    bool     first_word_invalid;
    uint8_t  mac[6];
    uint32_t at_ms;
    int8_t   iq[CSI_MAX_BYTES];
} csi_sample_t;

typedef struct {
    uint8_t           mac[6];
    volatile uint16_t frames;
    volatile uint32_t last_at_ms;
} csi_source_t;

typedef struct {
    bool               used;
    uint8_t            mac[6];
    uint32_t           accepted;
    uint32_t           dropped;
    uint32_t           last_at_ms;
    volatile uint32_t  queued_at_ms;
    /* Per-target CSI byte-length layout lock (prevents legacy/HT20/HE mixing) */
    uint16_t           layout_len[CSI_LAYOUT_SLOTS];
    uint32_t           layout_n[CSI_LAYOUT_SLOTS];
    uint16_t           locked_len;
    uint32_t           other_layout;
    csi_motion_model_t model;
} csi_target_t;

/* Lock-free SPSC queue: written by Wi-Fi CSI callback, drained by csi_dsp_task */
static csi_sample_t     s_queue[CSI_QUEUE_SIZE];
static volatile uint8_t s_q_wr = 0;
static volatile uint8_t s_q_rd = 0;
static volatile uint32_t s_seen = 0;
static volatile uint32_t s_dropped = 0;

static csi_source_t s_sources[CSI_SOURCE_SLOTS];
static csi_target_t s_targets[CSI_MAX_TARGETS];

static SemaphoreHandle_t s_csi_mtx = NULL;
static bool     s_enabled = false;
static uint32_t s_frames_rx = 0;
static uint8_t  s_tripwire_thresh = 45;
static uint8_t  s_latest_amp[CSI_SUBCARRIERS_VIS];

/* Fused multi-target state */
static bool     s_locked = false;
static uint8_t  s_best_mac[6];
static int8_t   s_best_rssi = -100;
static uint8_t  s_fused_score = 0;
static uint8_t  s_fused_amp = 0;
static uint8_t  s_fused_phase = 0;
static uint8_t  s_fused_corr = 0;
static uint8_t  s_fused_rel = 0;
static uint8_t  s_fused_state = CSI_STATE_CAL;
static uint8_t  s_fused_cal_pct = 0;
static uint8_t  s_active_targets = 0;
static uint16_t s_fused_rate = 0;
static uint8_t  s_motion_votes = 0;
static uint8_t  s_still_votes = 0;
static bool     s_presence = false;
static uint32_t s_last_motion_ms = 0;
static uint32_t s_last_rank_ms = 0;

static uint8_t  s_hist[CSI_HISTORY_LEN];
static uint8_t  s_hist_count = 0;

/* Perimeter Tripwire Sentry state */
static bool         s_sentry_armed = false;
static uint8_t      s_sentry_arming_s = 0;
static uint16_t     s_breach_count = 0;
static uint32_t     s_last_breach_s = 0;
static uint8_t      s_last_breach_peak = 0;
static csi_breach_t s_breaches[CSI_BREACH_LOG_MAX];
static uint8_t      s_breach_head = 0;
static uint8_t      s_breach_log_cnt = 0;

static inline uint32_t IRAM_ATTR csi_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

/* Ultra-fast Wi-Fi driver callback: count sources, rate-cap, copy raw I/Q into ring */
static void IRAM_ATTR csi_rx_cb(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (!info || !info->buf || info->len < 16) return;
    s_seen++;
    uint32_t now = csi_now_ms();

    /* Track busiest 16 ambient transmitters */
    int free_slot = -1;
    int oldest = 0;
    bool counted = false;
    for (int i = 0; i < CSI_SOURCE_SLOTS; i++) {
        if (s_sources[i].last_at_ms && memcmp(s_sources[i].mac, info->mac, 6) == 0) {
            if (s_sources[i].frames < 0xFFFFU) s_sources[i].frames++;
            s_sources[i].last_at_ms = now;
            counted = true;
            break;
        }
        if (!s_sources[i].last_at_ms) {
            if (free_slot < 0) free_slot = i;
        } else if (s_sources[i].last_at_ms < s_sources[oldest].last_at_ms) {
            oldest = i;
        }
    }
    if (!counted) {
        int slot = (free_slot >= 0) ? free_slot : oldest;
        memcpy(s_sources[slot].mac, info->mac, 6);
        s_sources[slot].frames = 1;
        s_sources[slot].last_at_ms = now;
    }

    /* Check if this transmitter is one of our active modelled targets */
    int want = -1;
    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && memcmp(s_targets[i].mac, info->mac, 6) == 0) {
            want = i;
            break;
        }
    }
    if (want < 0) return;

    /* Per-target 20ms rate cap keeps C6 soft-float CPU well within budget */
    if ((uint32_t)(now - s_targets[want].queued_at_ms) < CSI_MIN_GAP_MS) return;
    s_targets[want].queued_at_ms = now;

    uint8_t next = (uint8_t)((s_q_wr + 1U) % CSI_QUEUE_SIZE);
    if (next == s_q_rd) {
        s_dropped++;
        return;
    }

    csi_sample_t *s = &s_queue[s_q_wr];
    uint16_t clen = (info->len > CSI_MAX_BYTES) ? CSI_MAX_BYTES : (uint16_t)info->len;
    s->len = clen;
    s->rssi = (int8_t)info->rx_ctrl.rssi;
    s->first_word_invalid = info->first_word_invalid;
    s->at_ms = now;
    memcpy(s->mac, info->mac, 6);
    memcpy(s->iq, info->buf, clen);
    s_q_wr = next;
}

static int find_target_locked(const uint8_t mac[6])
{
    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && memcmp(s_targets[i].mac, mac, 6) == 0) return i;
    }
    return -1;
}

static int layout_bucket(csi_target_t *t, uint16_t len)
{
    for (int k = 0; k < CSI_LAYOUT_SLOTS; k++) {
        if (t->layout_len[k] == len) return k;
        if (t->layout_len[k] == 0) {
            t->layout_len[k] = len;
            return k;
        }
    }
    return -1;
}

static void rank_sources_locked(uint32_t now)
{
    /* Evict silent targets */
    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && (uint32_t)(now - s_targets[i].last_at_ms) > CSI_EVICT_MS) {
            s_targets[i].used = false;
        }
    }

    typedef struct { uint8_t mac[6]; uint16_t frames; } cand_t;
    cand_t cand[CSI_SOURCE_SLOTS];
    int n = 0;
    for (int i = 0; i < CSI_SOURCE_SLOTS; i++) {
        uint16_t f = s_sources[i].frames;
        s_sources[i].frames = 0;
        if (!s_sources[i].last_at_ms || f == 0) continue;
        if ((uint32_t)(now - s_sources[i].last_at_ms) > CSI_EVICT_MS) {
            s_sources[i].last_at_ms = 0;
            continue;
        }
        memcpy(cand[n].mac, s_sources[i].mac, 6);
        cand[n].frames = f;
        n++;
    }

    /* Insertion sort descending by frame rate */
    for (int i = 1; i < n; i++) {
        cand_t c = cand[i];
        int j = i;
        while (j > 0 && cand[j - 1].frames < c.frames) {
            cand[j] = cand[j - 1];
            j--;
        }
        cand[j] = c;
    }

    /* Promote top transmitters (>= 2 pkt/s over rank window) into free target slots */
    const uint16_t min_frames = 3;
    for (int i = 0; i < n; i++) {
        if (cand[i].frames < min_frames) break;
        if (find_target_locked(cand[i].mac) >= 0) continue;
        int slot = -1;
        for (int k = 0; k < CSI_MAX_TARGETS; k++) {
            if (!s_targets[k].used) { slot = k; break; }
        }
        if (slot < 0) break;

        csi_target_t *t = &s_targets[slot];
        memset(t, 0, sizeof(*t));
        memcpy(t->mac, cand[i].mac, 6);
        t->last_at_ms = now;
        t->queued_at_ms = 0;
        csi_model_reset(&t->model, now, CSI_CAL_MS, CSI_WINDOW_MS);
        t->used = true;
    }

    /* Update per-target CSI byte-length layout lock (3:1 hysteresis + decay) */
    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        csi_target_t *t = &s_targets[i];
        if (!t->used) continue;
        int best = -1, locked = -1;
        for (int k = 0; k < CSI_LAYOUT_SLOTS; k++) {
            if (t->layout_len[k] == 0) continue;
            if (t->layout_len[k] == t->locked_len) locked = k;
            if (best < 0 || t->layout_n[k] > t->layout_n[best]) best = k;
        }
        uint32_t locked_n = (locked >= 0) ? t->layout_n[locked] : 0;
        if (best >= 0 && t->layout_len[best] != t->locked_len &&
            t->layout_n[best] >= 8U && t->layout_n[best] >= 3U * locked_n) {
            t->locked_len = t->layout_len[best];
            csi_model_reset(&t->model, now, CSI_CAL_MS, CSI_WINDOW_MS);
            t->accepted = 0;
            t->dropped = 0;
        }
        for (int k = 0; k < CSI_LAYOUT_SLOTS; k++) {
            t->layout_n[k] -= t->layout_n[k] / 4U;
        }
    }
}

static void fuse_targets_locked(uint32_t now)
{
    typedef struct {
        uint8_t score, amp, phase, corr, rel;
        int8_t  rssi;
        uint8_t mac[6];
    } fcand_t;

    fcand_t best[3];
    memset(best, 0, sizeof(best));

    uint32_t rel_sum = 0, rate_sum = 0;
    uint8_t active = 0, calibrating = 0, cal_pct_max = 0, used_cnt = 0;
    uint8_t cal_pct_min = 100;

    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (!s_targets[i].used) continue;
        used_cnt++;
        csi_motion_model_t *m = &s_targets[i].model;
        csi_model_tick(m, now, s_targets[i].accepted, s_targets[i].dropped);
        rate_sum += m->samples_per_sec;

        uint8_t cp = csi_model_cal_percent(m, now);
        if (cp < cal_pct_min) cal_pct_min = cp;
        if (!m->calibrated) {
            calibrating++;
            if (cp > cal_pct_max) cal_pct_max = cp;
            continue;
        }
        if (m->reliability < 25) continue;

        active++;
        rel_sum += m->reliability;
        fcand_t c = {
            .score = m->motion_score,
            .amp   = m->amp_score,
            .phase = m->phase_score,
            .corr  = m->corr_score,
            .rel   = m->reliability,
            .rssi  = m->last_rssi,
        };
        memcpy(c.mac, s_targets[i].mac, 6);

        for (int s = 0; s < 3; s++) {
            if (c.score > best[s].score || (c.score == best[s].score && best[s].rel == 0)) {
                for (int mv = 2; mv > s; mv--) best[mv] = best[mv - 1];
                best[s] = c;
                break;
            }
        }
    }

    s_active_targets = used_cnt;
    s_fused_rate = (uint16_t)(rate_sum > 65535U ? 65535U : rate_sum);
    s_fused_rel = active ? (uint8_t)(rel_sum / active) : 0;
    s_fused_cal_pct = used_cnt ? (active ? 100 : cal_pct_min) : 0;

    uint32_t w = 0, ms = 0, as = 0, ps = 0, cs = 0;
    for (int i = 0; i < 3 && best[i].rel > 0; i++) {
        w  += best[i].rel;
        ms += (uint32_t)best[i].score * best[i].rel;
        as += (uint32_t)best[i].amp   * best[i].rel;
        ps += (uint32_t)best[i].phase * best[i].rel;
        cs += (uint32_t)best[i].corr  * best[i].rel;
    }

    s_fused_score = w ? (uint8_t)(ms / w) : 0;
    s_fused_amp   = w ? (uint8_t)(as / w) : 0;
    s_fused_phase = w ? (uint8_t)(ps / w) : 0;
    s_fused_corr  = w ? (uint8_t)(cs / w) : 0;

    if (best[0].rel > 0) {
        s_locked = true;
        s_best_rssi = best[0].rssi;
        memcpy(s_best_mac, best[0].mac, 6);
    } else {
        s_locked = (used_cnt > 0);
        int8_t best_r = -127;
        for (int i = 0; i < CSI_MAX_TARGETS; i++) {
            if (s_targets[i].used && s_targets[i].model.last_rssi > best_r) {
                best_r = s_targets[i].model.last_rssi;
                memcpy(s_best_mac, s_targets[i].mac, 6);
            }
        }
        s_best_rssi = (best_r > -127) ? best_r : -100;
    }

    if (!active && calibrating) {
        s_fused_state = CSI_STATE_CAL;
        s_fused_rel = cal_pct_max / 4U;
    } else if (!active) {
        s_fused_state = CSI_STATE_LOWDATA;
    } else if (s_fused_score >= CSI_MODEL_MOTION_THR) {
        if (s_motion_votes < 5) s_motion_votes++;
        s_still_votes = 0;
        s_fused_state = (s_motion_votes >= 2) ? CSI_STATE_MOTION : CSI_STATE_POSSIBLE;
    } else if (s_fused_score >= CSI_MODEL_POSSIBLE_THR) {
        s_motion_votes = 0;
        s_still_votes = 0;
        s_fused_state = CSI_STATE_POSSIBLE;
    } else {
        s_motion_votes = 0;
        if (s_still_votes < 3) s_still_votes++;
        if (s_still_votes >= 2) s_fused_state = CSI_STATE_STILL;
    }

    /* 15s Human Presence Latch */
    if (s_fused_state == CSI_STATE_MOTION) {
        s_presence = true;
        s_last_motion_ms = now;
    } else if (s_presence) {
        if (s_fused_state == CSI_STATE_CAL || s_fused_state == CSI_STATE_LOWDATA ||
            (uint32_t)(now - s_last_motion_ms) > CSI_HOLD_MS) {
            s_presence = false;
        }
    }
}

/* Lightweight consumer task: drains ring buffer off the Wi-Fi callback thread */
static void csi_dsp_task(void *arg)
{
    (void)arg;
    while (1) {
        uint32_t now = csi_now_ms();
        if (s_csi_mtx && xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(15)) == pdTRUE) {
            uint8_t budget = CSI_QUEUE_SIZE;
            while (s_q_rd != s_q_wr && budget--) {
                const csi_sample_t *s = &s_queue[s_q_rd];
                int t_idx = find_target_locked(s->mac);
                if (t_idx >= 0) {
                    csi_target_t *tg = &s_targets[t_idx];
                    tg->last_at_ms = s->at_ms;
                    int b = layout_bucket(tg, s->len);
                    if (b >= 0) tg->layout_n[b]++;
                    if (tg->locked_len == 0) tg->locked_len = s->len;

                    if (s->len == tg->locked_len) {
                        tg->accepted++;
                        s_frames_rx++;
                        uint8_t *vis = (t_idx == 0) ? s_latest_amp : NULL;
                        csi_model_add_sample(&tg->model, s->iq, s->len, s->rssi,
                                             s->at_ms, s->first_word_invalid, vis);
                    } else {
                        tg->other_layout++;
                    }
                }
                s_q_rd = (uint8_t)((s_q_rd + 1U) % CSI_QUEUE_SIZE);
            }

            if ((uint32_t)(now - s_last_rank_ms) >= CSI_RANK_MS) {
                s_last_rank_ms = now;
                rank_sources_locked(now);
            }
            xSemaphoreGive(s_csi_mtx);
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

esp_err_t csi_radar_init(void)
{
    if (!s_csi_mtx) {
        s_csi_mtx = xSemaphoreCreateMutex();
    }

#if CONFIG_ESP_WIFI_CSI_ENABLED
    /* Progressive ESP32-C6 CSI config probing (SquachWatch-CYD sense_c6 pattern) */
    static const struct {
        const char *name;
        uint8_t ht20, ht40, su, mu, dcm, bf;
    } tries[] = {
        { "legacy+ht20+ht40+he", 1, 1, 1, 1, 1, 1 },
        { "legacy+ht20+he",      1, 0, 1, 1, 1, 1 },
        { "legacy+ht20+he-su",   1, 0, 1, 0, 0, 0 },
        { "legacy+ht20",         1, 0, 0, 0, 0, 0 },
        { "legacy",              0, 0, 0, 0, 0, 0 },
    };

    esp_err_t err = esp_wifi_set_csi_rx_cb(csi_rx_cb, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_rx_cb failed: %s", esp_err_to_name(err));
        return err;
    }

    const char *accepted_cfg = NULL;
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        wifi_csi_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.enable = 1;
        cfg.acquire_csi_legacy = 1;
        cfg.acquire_csi_ht20 = tries[i].ht20;
        cfg.acquire_csi_ht40 = tries[i].ht40;
        cfg.acquire_csi_su = tries[i].su;
        cfg.acquire_csi_mu = tries[i].mu;
        cfg.acquire_csi_dcm = tries[i].dcm;
        cfg.acquire_csi_beamformed = tries[i].bf;
        cfg.acquire_csi_he_stbc = ESP_CSI_ACQUIRE_STBC_HELTF1;
        cfg.val_scale_cfg = 0;
        cfg.dump_ack_en = 0;

        err = esp_wifi_set_csi_config(&cfg);
        if (err == ESP_OK) {
            accepted_cfg = tries[i].name;
            break;
        }
    }
    if (!accepted_cfg) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_config rejected all C6 profiles");
        return err;
    }

    err = esp_wifi_set_csi(true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi(true) failed: %s", esp_err_to_name(err));
        return err;
    }

    s_enabled = true;
    s_last_rank_ms = csi_now_ms();
    xTaskCreate(csi_dsp_task, "csi_dsp", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "Wi-Fi 6 CSI 4-feature multi-target radar enabled (%s, cal=%us, thr=%u)",
             accepted_cfg, (unsigned)(CSI_CAL_MS / 1000U), s_tripwire_thresh);
    return ESP_OK;
#else
    ESP_LOGW(TAG, "CONFIG_ESP_WIFI_CSI_ENABLED not set");
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void csi_radar_recalibrate(void)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    uint32_t now = csi_now_ms();
    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used) {
            s_targets[i].accepted = 0;
            s_targets[i].dropped = 0;
            csi_model_reset(&s_targets[i].model, now, CSI_CAL_MS, CSI_WINDOW_MS);
        }
    }
    s_q_wr = s_q_rd = 0;
    s_fused_score = 0;
    s_fused_amp = 0;
    s_fused_phase = 0;
    s_fused_corr = 0;
    s_fused_rel = 0;
    s_fused_cal_pct = 0;
    s_fused_state = CSI_STATE_CAL;
    s_motion_votes = 0;
    s_still_votes = 0;
    s_presence = false;
    xSemaphoreGive(s_csi_mtx);
    ESP_LOGI(TAG, "CSI recalibrating empty room (%us MAD baseline)...", (unsigned)(CSI_CAL_MS / 1000U));
}

void csi_radar_set_threshold(uint8_t thresh)
{
    if (thresh < 10) thresh = 10;
    if (thresh > 95) thresh = 95;
    s_tripwire_thresh = thresh;
}

void csi_radar_set_sentry(bool armed)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    s_sentry_armed = armed;
    s_sentry_arming_s = armed ? 5U : 0U;
    xSemaphoreGive(s_csi_mtx);
    ESP_LOGI(TAG, "CSI Perimeter Tripwire Sentry %s", armed ? "ARMING (5s grace)" : "DISARMED");
}

void csi_radar_toggle_sentry(void)
{
    csi_radar_set_sentry(!s_sentry_armed);
}

void csi_radar_clear_breaches(void)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    s_breach_count = 0;
    s_last_breach_s = 0;
    s_last_breach_peak = 0;
    s_breach_head = 0;
    s_breach_log_cnt = 0;
    memset(s_breaches, 0, sizeof(s_breaches));
    xSemaphoreGive(s_csi_mtx);
}

bool csi_radar_hold_channel(void)
{
    return s_enabled && s_sentry_armed;
}

void csi_radar_tick_1hz(void)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    uint32_t now = csi_now_ms();
    fuse_targets_locked(now);

    uint8_t val = s_fused_score;
    if (s_hist_count < CSI_HISTORY_LEN) {
        s_hist[s_hist_count++] = val;
    } else {
        memmove(&s_hist[0], &s_hist[1], CSI_HISTORY_LEN - 1);
        s_hist[CSI_HISTORY_LEN - 1] = val;
    }

    bool log_breach = false;
    uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000LL);
    if (s_sentry_armed) {
        if (s_sentry_arming_s > 0) {
            s_sentry_arming_s--;
        } else if (s_fused_state != CSI_STATE_CAL && s_fused_state != CSI_STATE_LOWDATA &&
                   val >= s_tripwire_thresh &&
                   (s_fused_state == CSI_STATE_MOTION || val >= (uint8_t)(s_tripwire_thresh + 12U))) {
            /* Debounce distinct breach events to >= 4 seconds apart */
            if (s_last_breach_s == 0 || up_s >= s_last_breach_s + 4U) {
                s_breach_count++;
                s_last_breach_s = up_s;
                s_last_breach_peak = val;
                s_breaches[s_breach_head].uptime_s = up_s;
                s_breaches[s_breach_head].peak_score = val;
                s_breach_head = (uint8_t)((s_breach_head + 1U) % CSI_BREACH_LOG_MAX);
                if (s_breach_log_cnt < CSI_BREACH_LOG_MAX) s_breach_log_cnt++;
                log_breach = true;
            } else if (val > s_last_breach_peak) {
                s_last_breach_peak = val;
            }
        }
    }

    xSemaphoreGive(s_csi_mtx);

    if (log_breach) {
        ESP_LOGW(TAG, "CSI SENTRY BREACH #%u at %lus (motion=%u/100 A:%u P:%u C:%u)",
                 s_breach_count, (unsigned long)up_s, val,
                 s_fused_amp, s_fused_phase, s_fused_corr);
        sd_logger_record_csi_breach(up_s, val, s_tripwire_thresh);
    }
}

void csi_radar_get_snapshot(csi_radar_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000LL);
    out->enabled = s_enabled;
    out->locked = s_locked;
    memcpy(out->target_mac, s_best_mac, 6);
    out->target_rssi = s_best_rssi;
    out->motion_score = s_fused_score;
    out->tripwire_thresh = s_tripwire_thresh;
    out->motion_alert = (s_fused_state == CSI_STATE_MOTION) ||
                        (s_fused_score >= s_tripwire_thresh && s_fused_state >= CSI_STATE_STILL);
    out->frames_rx = s_frames_rx;
    memcpy(out->subcarrier_amp, s_latest_amp, sizeof(s_latest_amp));
    memcpy(out->history, s_hist, s_hist_count);
    out->history_count = s_hist_count;

    out->state = s_fused_state;
    out->cal_pct = s_fused_cal_pct;
    out->reliability = s_fused_rel;
    out->presence = s_presence;
    out->target_count = s_active_targets;
    out->samples_per_sec = s_fused_rate;
    out->amp_score = s_fused_amp;
    out->phase_score = s_fused_phase;
    out->corr_score = s_fused_corr;

    for (int i = 0; i < CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used) {
            out->path_score[i] = s_targets[i].model.calibrated ? s_targets[i].model.motion_score : 0;
            out->path_rssi[i]  = s_targets[i].model.last_rssi;
            out->path_id[i]    = ((uint16_t)s_targets[i].mac[4] << 8) | (uint16_t)s_targets[i].mac[5];
            out->path_rel[i]   = s_targets[i].model.reliability;
        }
    }

    out->sentry_armed = s_sentry_armed;
    out->sentry_arming_s = s_sentry_arming_s;
    out->breach_count = s_breach_count;
    out->last_breach_uptime_s = s_last_breach_s;
    out->last_breach_peak = s_last_breach_peak;
    out->sentry_breach_active = s_sentry_armed && (s_sentry_arming_s == 0) &&
                                (s_last_breach_s > 0) && (up_s <= s_last_breach_s + 8U);

    uint8_t start = (s_breach_log_cnt < CSI_BREACH_LOG_MAX) ? 0 : s_breach_head;
    for (uint8_t i = 0; i < s_breach_log_cnt; i++) {
        out->breaches[i] = s_breaches[(start + i) % CSI_BREACH_LOG_MAX];
    }
    out->breach_log_count = s_breach_log_cnt;
    xSemaphoreGive(s_csi_mtx);
}
