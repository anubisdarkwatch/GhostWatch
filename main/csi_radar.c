#include "csi_radar.h"

#include <math.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sd_logger.h"

static const char *TAG = "csi_radar";

static SemaphoreHandle_t s_csi_mtx = NULL;
static bool     s_enabled = false;
static bool     s_locked = false;
static uint8_t  s_target_mac[6];
static int8_t   s_target_rssi = -100;
static uint32_t s_frames_rx = 0;
static uint32_t s_frames_since_tick = 0;
static uint8_t  s_tripwire_thresh = 45;

static float    s_prev_amp[CSI_SUBCARRIERS_VIS];
static bool     s_has_prev = false;
static float    s_base_diff = 0.08f;
static float    s_ema_motion = 0.0f;
static uint8_t  s_latest_amp[CSI_SUBCARRIERS_VIS];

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

/* Called in Wi-Fi driver task context — keep math tight and lock non-blocking! */
static void csi_rx_cb(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (!info || !info->buf || info->len < 16) return;
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, 0) != pdTRUE) return;

    int8_t rssi = (int8_t)info->rx_ctrl.rssi;

    /* Lock onto the strongest steady Wi-Fi transmitter in the room */
    if (!s_locked) {
        if (rssi >= -78) {
            memcpy(s_target_mac, info->mac, 6);
            s_target_rssi = rssi;
            s_locked = true;
            s_has_prev = false;
        } else {
            xSemaphoreGive(s_csi_mtx);
            return;
        }
    } else if (memcmp(s_target_mac, info->mac, 6) != 0) {
        /* Switch target only if a significantly stronger AP appears */
        if (rssi > s_target_rssi + 12) {
            memcpy(s_target_mac, info->mac, 6);
            s_target_rssi = rssi;
            s_has_prev = false;
        } else {
            xSemaphoreGive(s_csi_mtx);
            return;
        }
    } else {
        s_target_rssi = (int8_t)((s_target_rssi * 3 + rssi) / 4);
    }

    /* Extract normalized subcarrier amplitudes from I/Q pairs */
    int start_off = info->first_word_invalid ? 4 : 0;
    int avail_pairs = (info->len - start_off) / 2;
    if (avail_pairs < 8) {
        xSemaphoreGive(s_csi_mtx);
        return;
    }

    int step = avail_pairs / CSI_SUBCARRIERS_VIS;
    if (step < 1) step = 1;

    float amp[CSI_SUBCARRIERS_VIS];
    float norm_sq = 0.0f;
    int used = 0;
    for (int i = 0; i < CSI_SUBCARRIERS_VIS; i++) {
        int idx = start_off + (i * step) * 2;
        if (idx + 1 >= info->len) {
            amp[i] = 0.0f;
            continue;
        }
        float im = (float)info->buf[idx];
        float re = (float)info->buf[idx + 1];
        float m = sqrtf(re * re + im * im);
        amp[i] = m;
        norm_sq += m * m;
        used++;
    }

    float norm = sqrtf(norm_sq);
    if (norm < 1.0f || used < 8) {
        xSemaphoreGive(s_csi_mtx);
        return;
    }

    /* Normalize amplitude profile so AGC gain shifts don't fake motion */
    for (int i = 0; i < CSI_SUBCARRIERS_VIS; i++) {
        amp[i] /= norm;
        int scaled = (int)(amp[i] * 320.0f);
        if (scaled > 100) scaled = 100;
        s_latest_amp[i] = (uint8_t)scaled;
    }

    if (s_has_prev) {
        float diff_sum = 0.0f;
        for (int i = 0; i < CSI_SUBCARRIERS_VIS; i++) {
            float d = amp[i] - s_prev_amp[i];
            diff_sum += d * d;
        }
        float l2 = sqrtf(diff_sum);

        /* Adaptive quiet-room floor */
        if (l2 < s_base_diff * 1.4f) {
            s_base_diff = s_base_diff * 0.96f + l2 * 0.04f;
            if (s_base_diff < 0.025f) s_base_diff = 0.025f;
        }

        float ratio = (l2 - s_base_diff) / (s_base_diff * 1.8f + 0.03f);
        if (ratio < 0.0f) ratio = 0.0f;
        float inst_score = ratio * 48.0f;
        if (inst_score > 100.0f) inst_score = 100.0f;
        s_ema_motion = s_ema_motion * 0.72f + inst_score * 0.28f;
    }

    memcpy(s_prev_amp, amp, sizeof(amp));
    s_has_prev = true;
    s_frames_rx++;
    s_frames_since_tick++;
    xSemaphoreGive(s_csi_mtx);
}

esp_err_t csi_radar_init(void)
{
    if (!s_csi_mtx) {
        s_csi_mtx = xSemaphoreCreateMutex();
    }

#if CONFIG_ESP_WIFI_CSI_ENABLED
    wifi_csi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.enable = 1;
    cfg.acquire_csi_legacy = 1;
    cfg.acquire_csi_ht20 = 1;
    cfg.acquire_csi_su = 1;
    cfg.acquire_csi_mu = 1;
    cfg.val_scale_cfg = 0;

    esp_err_t err = esp_wifi_set_csi_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_config failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_wifi_set_csi_rx_cb(csi_rx_cb, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_rx_cb failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_wifi_set_csi(true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi(true) failed: %s", esp_err_to_name(err));
        return err;
    }
    s_enabled = true;
    ESP_LOGI(TAG, "Wi-Fi 6 CSI passive motion radar enabled (tripwire=%u)", s_tripwire_thresh);
    return ESP_OK;
#else
    ESP_LOGW(TAG, "CONFIG_ESP_WIFI_CSI_ENABLED not set");
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void csi_radar_recalibrate(void)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    s_locked = false;
    s_has_prev = false;
    s_base_diff = 0.08f;
    s_ema_motion = 0.0f;
    s_target_rssi = -100;
    xSemaphoreGive(s_csi_mtx);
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

void csi_radar_tick_1hz(void)
{
    if (!s_csi_mtx || xSemaphoreTake(s_csi_mtx, pdMS_TO_TICKS(30)) != pdTRUE) return;

    if (s_frames_since_tick == 0) {
        s_ema_motion *= 0.80f;
    }
    s_frames_since_tick = 0;

    uint8_t val = (uint8_t)fminf(100.0f, fmaxf(0.0f, s_ema_motion));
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
        } else if (s_locked && val >= s_tripwire_thresh) {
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
        ESP_LOGW(TAG, "CSI SENTRY BREACH #%u at %lus (motion=%u/100)",
                 s_breach_count, (unsigned long)up_s, val);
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
    memcpy(out->target_mac, s_target_mac, 6);
    out->target_rssi = s_target_rssi;
    out->motion_score = (uint8_t)fminf(100.0f, fmaxf(0.0f, s_ema_motion));
    out->tripwire_thresh = s_tripwire_thresh;
    out->motion_alert = (out->motion_score >= s_tripwire_thresh) && s_locked;
    out->frames_rx = s_frames_rx;
    memcpy(out->subcarrier_amp, s_latest_amp, sizeof(s_latest_amp));
    memcpy(out->history, s_hist, s_hist_count);
    out->history_count = s_hist_count;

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
