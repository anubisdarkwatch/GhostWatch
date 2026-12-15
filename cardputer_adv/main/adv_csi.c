/*
 * GhostWatch Cardputer-Adv Native ESP32-S3 Hardware CSI Engine
 *
 * Upgrades Standalone mode from coarse AP-RSSI to real ESP32-S3 hardware Wi-Fi
 * CSI using the 4-feature robust CsiMotionModel (ESP32Marauder / SquachWatch-CYD, MIT),
 * 4-target multi-path fusion, per-target tone-layout locking, 15s MAD empty-room
 * calibration, voting hysteresis, and a 15s human presence latch.
 */
#include "adv_csi.h"

#include <math.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "adv_csi";

#define S3_CSI_QUEUE_SIZE    32
#define S3_CSI_MAX_BYTES     256
#define S3_CSI_MAX_TARGETS   4
#define S3_CSI_SOURCE_SLOTS  16
#define S3_CSI_LAYOUT_SLOTS  4
#define S3_CSI_RANK_MS       2000U
#define S3_CSI_EVICT_MS      10000U
#define S3_CSI_MIN_GAP_MS    20U
#define S3_CSI_CAL_MS        15000U
#define S3_CSI_WINDOW_MS     1000U
#define S3_CSI_HOLD_MS       15000U

typedef struct {
    uint16_t len;
    int8_t   rssi;
    bool     first_word_invalid;
    uint8_t  mac[6];
    uint32_t at_ms;
    int8_t   iq[S3_CSI_MAX_BYTES];
} s3_csi_sample_t;

typedef struct {
    uint8_t           mac[6];
    volatile uint16_t frames;
    volatile uint32_t last_at_ms;
} s3_csi_source_t;

typedef struct {
    bool               used;
    uint8_t            mac[6];
    uint32_t           accepted;
    uint32_t           dropped;
    uint32_t           last_at_ms;
    volatile uint32_t  queued_at_ms;
    uint16_t           layout_len[S3_CSI_LAYOUT_SLOTS];
    uint32_t           layout_n[S3_CSI_LAYOUT_SLOTS];
    uint16_t           locked_len;
    csi_motion_model_t model;
} s3_csi_target_t;

static s3_csi_sample_t  s_q[S3_CSI_QUEUE_SIZE];
static volatile uint8_t s_q_wr = 0;
static volatile uint8_t s_q_rd = 0;
static s3_csi_source_t  s_sources[S3_CSI_SOURCE_SLOTS];
static s3_csi_target_t  s_targets[S3_CSI_MAX_TARGETS];

static SemaphoreHandle_t s_mtx = NULL;
static volatile bool     s_active = false;
static uint8_t           s_channel = 6;
static uint32_t          s_last_rank_ms = 0;

static adv_csi_snap_t    s_snap;
static uint8_t           s_motion_votes = 0;
static uint8_t           s_still_votes = 0;
static uint32_t          s_last_motion_ms = 0;

/* VITALS breathing-band DSP (20 Hz -> 50 ms frames, 15s = 300-sample autocorrelation ring) */
#define VIT_RING_LEN  300
#define VIT_FRAME_MS  50U
static float    s_vit_ring[VIT_RING_LEN];
static uint16_t s_vit_head = 0;
static uint16_t s_vit_count = 0;
static float    s_vit_acc = 0.0f;
static uint16_t s_vit_acc_n = 0;
static uint32_t s_vit_frame_ms = 0;
static float    s_vit_slow_ema = 0.0f;
static float    s_vit_lp = 0.0f;
static bool     s_vit_init = false;

static void vitals_reset_locked(void)
{
    memset(s_vit_ring, 0, sizeof(s_vit_ring));
    s_vit_head = 0;
    s_vit_count = 0;
    s_vit_acc = 0.0f;
    s_vit_acc_n = 0;
    s_vit_frame_ms = 0;
    s_vit_slow_ema = 0.0f;
    s_vit_lp = 0.0f;
    s_vit_init = false;
}

static void vitals_ingest_locked(const csi_motion_model_t *m, uint32_t now_ms)
{
    if (!m || m->prev_carrier_count < 8) return;
    /* Weighted contrast across lower vs upper half of normalized subcarriers captures subtle chest multipath shift */
    uint8_t n = m->prev_carrier_count;
    float env = 0.0f;
    for (uint8_t i = 0; i < n; i++) {
        float w = (i & 1U) ? 1.0f : -0.5f;
        env += m->prev_norm[i] * w;
    }
    env /= (float)n;
    s_vit_acc += env;
    s_vit_acc_n++;

    if (s_vit_frame_ms == 0) {
        s_vit_frame_ms = now_ms;
        return;
    }
    if ((uint32_t)(now_ms - s_vit_frame_ms) >= VIT_FRAME_MS) {
        s_vit_frame_ms = now_ms - ((now_ms - s_vit_frame_ms) % VIT_FRAME_MS);
        float sample = (s_vit_acc_n > 0) ? (s_vit_acc / (float)s_vit_acc_n) : s_vit_slow_ema;
        s_vit_acc = 0.0f;
        s_vit_acc_n = 0;

        if (!s_vit_init) {
            s_vit_slow_ema = sample;
            s_vit_lp = 0.0f;
            s_vit_init = true;
        } else {
            /* High-pass (~5s EMA drift removal) + Low-pass (~0.8 Hz) -> breathing band (0.12..0.55 Hz) */
            s_vit_slow_ema += (sample - s_vit_slow_ema) * 0.015f;
            float hp = sample - s_vit_slow_ema;
            s_vit_lp += (hp - s_vit_lp) * 0.22f;
        }
        s_vit_ring[s_vit_head] = s_vit_lp;
        s_vit_head = (uint16_t)((s_vit_head + 1U) % VIT_RING_LEN);
        if (s_vit_count < VIT_RING_LEN) s_vit_count++;
    }
}

static void vitals_estimate_locked(adv_csi_snap_t *out)
{
    out->vitals_bpm = 0;
    out->vitals_conf = 0;
    out->vitals_wave_len = 0;
    if (s_vit_count < 120) return; /* Need at least 6 seconds of 20 Hz frames */

    /* Extract chronological window */
    uint16_t N = s_vit_count;
    float mean = 0.0f;
    for (uint16_t i = 0; i < N; i++) {
        uint16_t idx = (uint16_t)((s_vit_head + VIT_RING_LEN - N + i) % VIT_RING_LEN);
        mean += s_vit_ring[idx];
    }
    mean /= (float)N;

    float var = 0.0f;
    float abs_max = 1e-5f;
    for (uint16_t i = 0; i < N; i++) {
        uint16_t idx = (uint16_t)((s_vit_head + VIT_RING_LEN - N + i) % VIT_RING_LEN);
        float v = s_vit_ring[idx] - mean;
        var += v * v;
        if (fabsf(v) > abs_max) abs_max = fabsf(v);
    }

    /* Downsample last ~10s into 48-point sparkline waveform (0..100) */
    uint16_t w_span = (N < 200) ? N : 200;
    for (uint8_t b = 0; b < ADV_CSI_VITALS_WAVE; b++) {
        uint16_t off = (uint16_t)((b * w_span) / ADV_CSI_VITALS_WAVE);
        uint16_t idx = (uint16_t)((s_vit_head + VIT_RING_LEN - w_span + off) % VIT_RING_LEN);
        float norm = 50.0f + ((s_vit_ring[idx] - mean) / abs_max) * 44.0f;
        if (norm < 2.0f) norm = 2.0f;
        if (norm > 98.0f) norm = 98.0f;
        out->vitals_wave[b] = (uint8_t)norm;
    }
    out->vitals_wave_len = ADV_CSI_VITALS_WAVE;

    if (var < 1e-8f) return;

    /* Normalized autocorrelation over lags 36..160 (1.8s..8.0s period => 7.5..33.3 BPM) */
    float best_r = 0.0f;
    uint16_t best_lag = 0;
    uint16_t max_lag = (N / 2U < 160U) ? (N / 2U) : 160U;
    for (uint16_t lag = 36; lag <= max_lag; lag += 2) {
        float num = 0.0f, e1 = 0.0f, e2 = 0.0f;
        uint16_t pairs = N - lag;
        for (uint16_t i = 0; i < pairs; i++) {
            uint16_t i1 = (uint16_t)((s_vit_head + VIT_RING_LEN - N + i) % VIT_RING_LEN);
            uint16_t i2 = (uint16_t)((s_vit_head + VIT_RING_LEN - N + i + lag) % VIT_RING_LEN);
            float a = s_vit_ring[i1] - mean;
            float b = s_vit_ring[i2] - mean;
            num += a * b;
            e1  += a * a;
            e2  += b * b;
        }
        float den = sqrtf(e1 * e2);
        if (den > 1e-8f) {
            float r = num / den;
            if (r > best_r) {
                best_r = r;
                best_lag = lag;
            }
        }
    }

    if (best_lag >= 36 && best_r >= 0.22f) {
        /* 20 Hz => BPM = (60 * 20) / lag = 1200 / lag */
        uint32_t bpm = (1200U + best_lag / 2U) / best_lag;
        if (bpm >= 7 && bpm <= 34) {
            out->vitals_bpm = (uint8_t)bpm;
            int conf = (int)(best_r * 100.0f);
            if (conf > 100) conf = 100;
            out->vitals_conf = (uint8_t)conf;
        }
    }
}

static inline uint32_t IRAM_ATTR s3_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void IRAM_ATTR s3_csi_cb(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (!s_active || !info || !info->buf || info->len < 16) return;
    uint32_t now = s3_now_ms();

    int free_slot = -1, oldest = 0;
    bool counted = false;
    for (int i = 0; i < S3_CSI_SOURCE_SLOTS; i++) {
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

    int want = -1;
    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && memcmp(s_targets[i].mac, info->mac, 6) == 0) {
            want = i;
            break;
        }
    }
    if (want < 0) return;

    if ((uint32_t)(now - s_targets[want].queued_at_ms) < S3_CSI_MIN_GAP_MS) return;
    s_targets[want].queued_at_ms = now;

    uint8_t next = (uint8_t)((s_q_wr + 1U) % S3_CSI_QUEUE_SIZE);
    if (next == s_q_rd) return;

    s3_csi_sample_t *s = &s_q[s_q_wr];
    uint16_t clen = (info->len > S3_CSI_MAX_BYTES) ? S3_CSI_MAX_BYTES : (uint16_t)info->len;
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
    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && memcmp(s_targets[i].mac, mac, 6) == 0) return i;
    }
    return -1;
}

static int layout_bucket(s3_csi_target_t *t, uint16_t len)
{
    for (int k = 0; k < S3_CSI_LAYOUT_SLOTS; k++) {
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
    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used && (uint32_t)(now - s_targets[i].last_at_ms) > S3_CSI_EVICT_MS) {
            s_targets[i].used = false;
        }
    }

    typedef struct { uint8_t mac[6]; uint16_t frames; } cand_t;
    cand_t cand[S3_CSI_SOURCE_SLOTS];
    int n = 0;
    for (int i = 0; i < S3_CSI_SOURCE_SLOTS; i++) {
        uint16_t f = s_sources[i].frames;
        s_sources[i].frames = 0;
        if (!s_sources[i].last_at_ms || f == 0) continue;
        if ((uint32_t)(now - s_sources[i].last_at_ms) > S3_CSI_EVICT_MS) {
            s_sources[i].last_at_ms = 0;
            continue;
        }
        memcpy(cand[n].mac, s_sources[i].mac, 6);
        cand[n].frames = f;
        n++;
    }

    for (int i = 1; i < n; i++) {
        cand_t c = cand[i];
        int j = i;
        while (j > 0 && cand[j - 1].frames < c.frames) {
            cand[j] = cand[j - 1];
            j--;
        }
        cand[j] = c;
    }

    for (int i = 0; i < n; i++) {
        if (cand[i].frames < 3) break;
        if (find_target_locked(cand[i].mac) >= 0) continue;
        int slot = -1;
        for (int k = 0; k < S3_CSI_MAX_TARGETS; k++) {
            if (!s_targets[k].used) { slot = k; break; }
        }
        if (slot < 0) break;

        s3_csi_target_t *t = &s_targets[slot];
        memset(t, 0, sizeof(*t));
        memcpy(t->mac, cand[i].mac, 6);
        t->last_at_ms = now;
        csi_model_reset(&t->model, now, S3_CSI_CAL_MS, S3_CSI_WINDOW_MS);
        t->used = true;
    }

    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
        s3_csi_target_t *t = &s_targets[i];
        if (!t->used) continue;
        int best = -1, locked = -1;
        for (int k = 0; k < S3_CSI_LAYOUT_SLOTS; k++) {
            if (t->layout_len[k] == 0) continue;
            if (t->layout_len[k] == t->locked_len) locked = k;
            if (best < 0 || t->layout_n[k] > t->layout_n[best]) best = k;
        }
        uint32_t locked_n = (locked >= 0) ? t->layout_n[locked] : 0;
        if (best >= 0 && t->layout_len[best] != t->locked_len &&
            t->layout_n[best] >= 8U && t->layout_n[best] >= 3U * locked_n) {
            t->locked_len = t->layout_len[best];
            csi_model_reset(&t->model, now, S3_CSI_CAL_MS, S3_CSI_WINDOW_MS);
            t->accepted = 0;
            t->dropped = 0;
        }
        for (int k = 0; k < S3_CSI_LAYOUT_SLOTS; k++) {
            t->layout_n[k] -= t->layout_n[k] / 4U;
        }
    }
}

static void s3_csi_task(void *arg)
{
    (void)arg;
    while (1) {
        if (!s_active) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        uint32_t now = s3_now_ms();
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
            uint8_t budget = S3_CSI_QUEUE_SIZE;
            while (s_q_rd != s_q_wr && budget--) {
                const s3_csi_sample_t *s = &s_q[s_q_rd];
                int t_idx = find_target_locked(s->mac);
                if (t_idx >= 0) {
                    s3_csi_target_t *tg = &s_targets[t_idx];
                    tg->last_at_ms = s->at_ms;
                    int b = layout_bucket(tg, s->len);
                    if (b >= 0) tg->layout_n[b]++;
                    if (tg->locked_len == 0) tg->locked_len = s->len;
                    if (s->len == tg->locked_len) {
                        tg->accepted++;
                        csi_model_add_sample(&tg->model, s->iq, s->len, s->rssi,
                                             s->at_ms, s->first_word_invalid, NULL);
                        if (t_idx == 0) {
                            vitals_ingest_locked(&tg->model, s->at_ms);
                        }
                    }
                }
                s_q_rd = (uint8_t)((s_q_rd + 1U) % S3_CSI_QUEUE_SIZE);
            }
            if ((uint32_t)(now - s_last_rank_ms) >= S3_CSI_RANK_MS) {
                s_last_rank_ms = now;
                rank_sources_locked(now);
            }
            xSemaphoreGive(s_mtx);
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

void adv_csi_init(void)
{
    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutex();
        xTaskCreate(s3_csi_task, "s3_csi", 4096, NULL, 3, NULL);
    }
}

static void reset_state_locked(uint32_t now)
{
    memset(s_targets, 0, sizeof(s_targets));
    memset(s_sources, 0, sizeof(s_sources));
    memset(&s_snap, 0, sizeof(s_snap));
    s_snap.state = CSI_STATE_CAL;
    s_q_wr = s_q_rd = 0;
    s_motion_votes = 0;
    s_still_votes = 0;
    s_last_motion_ms = 0;
    s_last_rank_ms = now;
    vitals_reset_locked();
}

void adv_csi_set_active(bool active, uint8_t channel)
{
#if CONFIG_ESP_WIFI_CSI_ENABLED
    if (channel < 1 || channel > 13) channel = 6;
    if (active == s_active && (!active || channel == s_channel)) return;

    if (!active) {
        s_active = false;
        esp_wifi_set_csi(false);
        esp_wifi_set_csi_rx_cb(NULL, NULL);
        esp_wifi_set_promiscuous(false);
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_snap.active = false;
            xSemaphoreGive(s_mtx);
        }
        ESP_LOGI(TAG, "Native ESP32-S3 CSI stopped");
        return;
    }

    esp_wifi_scan_stop();
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        reset_state_locked(s3_now_ms());
        s_channel = channel;
        xSemaphoreGive(s_mtx);
    }

    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    wifi_promiscuous_filter_t f = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA
    };
    esp_wifi_set_promiscuous_filter(&f);
    esp_wifi_set_promiscuous(true);

    if (esp_wifi_set_csi_rx_cb(s3_csi_cb, NULL) != ESP_OK) {
        esp_wifi_set_promiscuous(false);
        return;
    }

    /* Progressive ESP32-S3 CSI config probing (SquachWatch-CYD sense-s3 pattern) */
    static const struct {
        const char *name;
        bool lltf, htltf, stbc, merge;
    } tries[] = {
        { "lltf+htltf+stbc+merge", true,  true,  true,  true  },
        { "lltf+htltf",            true,  true,  false, false },
        { "htltf",                 false, true,  false, false },
        { "lltf",                  true,  false, false, false },
    };

    const char *took = NULL;
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        wifi_csi_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.lltf_en = tries[i].lltf;
        cfg.htltf_en = tries[i].htltf;
        cfg.stbc_htltf2_en = tries[i].stbc;
        cfg.ltf_merge_en = tries[i].merge;
        cfg.channel_filter_en = true;
        cfg.manu_scale = false;
        cfg.shift = 0;
        if (esp_wifi_set_csi_config(&cfg) == ESP_OK) {
            took = tries[i].name;
            break;
        }
    }

    if (!took || esp_wifi_set_csi(true) != ESP_OK) {
        esp_wifi_set_csi_rx_cb(NULL, NULL);
        esp_wifi_set_promiscuous(false);
        ESP_LOGW(TAG, "Failed to start native S3 CSI");
        return;
    }

    s_active = true;
    ESP_LOGI(TAG, "Native ESP32-S3 CSI active on ch %u (%s)", channel, took);
#else
    (void)active;
    (void)channel;
#endif
}

bool adv_csi_is_active(void)
{
    return s_active;
}

void adv_csi_recalibrate(void)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    uint32_t now = s3_now_ms();
    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
        if (s_targets[i].used) {
            s_targets[i].accepted = 0;
            s_targets[i].dropped = 0;
            csi_model_reset(&s_targets[i].model, now, S3_CSI_CAL_MS, S3_CSI_WINDOW_MS);
        }
    }
    s_q_wr = s_q_rd = 0;
    s_motion_votes = 0;
    s_still_votes = 0;
    s_snap.motion_score = 0;
    s_snap.cal_pct = 0;
    s_snap.state = CSI_STATE_CAL;
    s_snap.presence = false;
    vitals_reset_locked();
    xSemaphoreGive(s_mtx);
}

void adv_csi_tick_1hz(adv_csi_snap_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_active || !s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    uint32_t now = s3_now_ms();
    typedef struct { uint8_t score, amp, phase, corr, rel; } fcand_t;
    fcand_t best[3];
    memset(best, 0, sizeof(best));

    uint32_t rel_sum = 0, rate_sum = 0;
    uint8_t active = 0, calibrating = 0, cal_pct_max = 0, cal_pct_min = 100, used_cnt = 0;

    for (int i = 0; i < S3_CSI_MAX_TARGETS; i++) {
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
        fcand_t c = { m->motion_score, m->amp_score, m->phase_score, m->corr_score, m->reliability };
        for (int s = 0; s < 3; s++) {
            if (c.score > best[s].score || (c.score == best[s].score && best[s].rel == 0)) {
                for (int mv = 2; mv > s; mv--) best[mv] = best[mv - 1];
                best[s] = c;
                break;
            }
        }
    }

    uint32_t w = 0, ms = 0, as = 0, ps = 0, cs = 0;
    for (int i = 0; i < 3 && best[i].rel > 0; i++) {
        w  += best[i].rel;
        ms += (uint32_t)best[i].score * best[i].rel;
        as += (uint32_t)best[i].amp   * best[i].rel;
        ps += (uint32_t)best[i].phase * best[i].rel;
        cs += (uint32_t)best[i].corr  * best[i].rel;
    }

    s_snap.active = true;
    s_snap.channel = s_channel;
    s_snap.target_count = used_cnt;
    s_snap.samples_per_sec = (uint16_t)(rate_sum > 65535U ? 65535U : rate_sum);
    s_snap.reliability = active ? (uint8_t)(rel_sum / active) : 0;
    s_snap.cal_pct = used_cnt ? (active ? 100 : cal_pct_min) : 0;
    s_snap.motion_score = w ? (uint8_t)(ms / w) : 0;
    s_snap.amp_score    = w ? (uint8_t)(as / w) : 0;
    s_snap.phase_score  = w ? (uint8_t)(ps / w) : 0;
    s_snap.corr_score   = w ? (uint8_t)(cs / w) : 0;

    if (!active && calibrating) {
        s_snap.state = CSI_STATE_CAL;
        s_snap.reliability = cal_pct_max / 4U;
    } else if (!active) {
        s_snap.state = CSI_STATE_LOWDATA;
    } else if (s_snap.motion_score >= CSI_MODEL_MOTION_THR) {
        if (s_motion_votes < 5) s_motion_votes++;
        s_still_votes = 0;
        s_snap.state = (s_motion_votes >= 2) ? CSI_STATE_MOTION : CSI_STATE_POSSIBLE;
    } else if (s_snap.motion_score >= CSI_MODEL_POSSIBLE_THR) {
        s_motion_votes = 0;
        s_still_votes = 0;
        s_snap.state = CSI_STATE_POSSIBLE;
    } else {
        s_motion_votes = 0;
        if (s_still_votes < 3) s_still_votes++;
        if (s_still_votes >= 2) s_snap.state = CSI_STATE_STILL;
    }

    if (s_snap.state == CSI_STATE_MOTION) {
        s_snap.presence = true;
        s_last_motion_ms = now;
    } else if (s_snap.presence) {
        if (s_snap.state == CSI_STATE_CAL || s_snap.state == CSI_STATE_LOWDATA ||
            (uint32_t)(now - s_last_motion_ms) > S3_CSI_HOLD_MS) {
            s_snap.presence = false;
        }
    }

    for (int i = 0; i < ADV_CSI_MAX_PATHS; i++) {
        if (s_targets[i].used) {
            s_snap.path_score[i] = s_targets[i].model.calibrated ? s_targets[i].model.motion_score : 0;
            s_snap.path_rssi[i]  = s_targets[i].model.last_rssi;
            s_snap.path_id[i]    = ((uint16_t)s_targets[i].mac[4] << 8) | (uint16_t)s_targets[i].mac[5];
        } else {
            s_snap.path_score[i] = 0;
            s_snap.path_rssi[i]  = -100;
            s_snap.path_id[i]    = 0;
        }
    }
    vitals_estimate_locked(&s_snap);

    *out = s_snap;
    xSemaphoreGive(s_mtx);
}
