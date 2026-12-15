#include "csi_motion_model.h"

#include <math.h>
#include <string.h>

static inline float clampf_local(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static float median4(float a, float b, float c, float d)
{
    float mn = fminf(fminf(a, b), fminf(c, d));
    float mx = fmaxf(fmaxf(a, b), fmaxf(c, d));
    return (a + b + c + d - mn - mx) * 0.5f;
}

static float robust_median(float *vals, size_t count)
{
    for (size_t i = 1; i < count; i++) {
        float v = vals[i];
        size_t j = i;
        while (j > 0 && vals[j - 1] > v) {
            vals[j] = vals[j - 1];
            j--;
        }
        vals[j] = v;
    }
    if (count == 0) return 0.0f;
    if (count & 1U) return vals[count / 2];
    return (vals[count / 2 - 1] + vals[count / 2]) * 0.5f;
}

static float feature_std(float sum, float sum_sq, uint16_t count)
{
    if (count < 2) return 0.0f;
    float mean = sum / (float)count;
    float var = sum_sq / (float)count - mean * mean;
    return sqrtf(clampf_local(var, 0.0f, 1000000.0f));
}

static void clear_window(csi_motion_model_t *m, uint32_t now_ms)
{
    memset(m->mag_sum, 0, sizeof(m->mag_sum));
    memset(m->mag_sq_sum, 0, sizeof(m->mag_sq_sum));
    memset(m->feat_sum, 0, sizeof(m->feat_sum));
    memset(m->feat_sq_sum, 0, sizeof(m->feat_sq_sum));
    m->window_samples = 0;
    m->pair_samples = 0;
    m->carrier_count = 0;
    m->window_started_ms = now_ms;
}

static void finish_calibration(csi_motion_model_t *m)
{
    if (m->cal_window_count == 0) return;

    float work[CSI_MODEL_MAX_CAL_WIN];
    size_t n = m->cal_window_count;

    for (size_t f = 0; f < CSI_MODEL_FEAT_COUNT; f++) {
        for (size_t i = 0; i < n; i++) {
            work[i] = m->cal_features[i][f];
        }
        m->feat_median[f] = robust_median(work, n);

        for (size_t i = 0; i < n; i++) {
            work[i] = fabsf(m->cal_features[i][f] - m->feat_median[f]);
        }
        float mad = robust_median(work, n) * 1.4826f;
        float flr = m->feat_median[f] * 0.05f;
        float sc = (mad > flr) ? mad : flr;
        m->feat_scale[f] = clampf_local(sc, 1e-4f, 1000000.0f);
    }

    for (size_t i = 0; i < n; i++) {
        float z[CSI_MODEL_FEAT_COUNT];
        for (size_t f = 0; f < CSI_MODEL_FEAT_COUNT; f++) {
            z[f] = clampf_local((m->cal_features[i][f] - m->feat_median[f]) / m->feat_scale[f],
                                0.0f, 10.0f);
        }
        work[i] = median4(z[0], z[1], z[2], z[3]);
    }
    /* Sort fused calibration z-scores and pick the 85th percentile */
    robust_median(work, n);
    size_t pct = (n * 85U + 99U) / 100U;
    if (pct > 0) pct--;
    if (pct >= n) pct = n - 1;
    m->motion_thresh_z = clampf_local(work[pct], 0.75f, 4.0f);

    if (m->live_count > 0) {
        m->live_median = m->live_sum / (float)m->live_count;
        m->live_scale = clampf_local(m->live_median * 0.25f, 1e-4f, 1000000.0f);
    }
    m->live_z = 0.0f;
    m->calibrated = true;
    m->state = CSI_STATE_LOWDATA;
}

static void finish_window(csi_motion_model_t *m, uint32_t now_ms)
{
    if (m->window_samples >= 2 && m->pair_samples >= 2 && m->carrier_count > 0) {
        float amp_var = 0.0f;
        for (size_t i = 0; i < m->carrier_count; i++) {
            float mean = m->mag_sum[i] / (float)m->window_samples;
            float v = m->mag_sq_sum[i] / (float)m->window_samples - mean * mean;
            amp_var += sqrtf(clampf_local(v, 0.0f, 1000000.0f));
        }

        float feats[CSI_MODEL_FEAT_COUNT] = {
            amp_var / (float)m->carrier_count,
            feature_std(m->feat_sum[0], m->feat_sq_sum[0], m->pair_samples),
            feature_std(m->feat_sum[1], m->feat_sq_sum[1], m->pair_samples),
            feature_std(m->feat_sum[2], m->feat_sq_sum[2], m->pair_samples),
        };

        if (!m->calibrated && m->cal_window_count < CSI_MODEL_MAX_CAL_WIN) {
            memcpy(m->cal_features[m->cal_window_count], feats, sizeof(feats));
            m->cal_window_count++;
        }
        if (!m->calibrated && (now_ms - m->started_ms) >= m->calibration_ms) {
            finish_calibration(m);
        }

        if (m->calibrated) {
            float z[CSI_MODEL_FEAT_COUNT];
            for (size_t i = 0; i < CSI_MODEL_FEAT_COUNT; i++) {
                z[i] = clampf_local((feats[i] - m->feat_median[i]) / m->feat_scale[i],
                                    0.0f, 10.0f);
            }
            float fused = median4(z[0], z[1], z[2], z[3]);
            float mapped = clampf_local((fused / m->motion_thresh_z) * (float)CSI_MODEL_MOTION_THR,
                                        0.0f, 100.0f);
            m->amp_score   = (uint8_t)(clampf_local(z[0] * 20.0f, 0.0f, 100.0f) + 0.5f);
            m->corr_score  = (uint8_t)(clampf_local(z[1] * 20.0f, 0.0f, 100.0f) + 0.5f);
            m->phase_score = (uint8_t)(clampf_local(z[2] * 20.0f, 0.0f, 100.0f) + 0.5f);

            m->smoothed_score += (mapped - m->smoothed_score) * 0.55f;
            m->motion_score = (uint8_t)(clampf_local(m->smoothed_score + 0.5f, 0.0f, 100.0f));
        }
    }
    clear_window(m, now_ms);
}

void csi_model_reset(csi_motion_model_t *m, uint32_t now_ms,
                     uint32_t calibration_ms, uint32_t window_ms)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->started_ms = now_ms;
    m->calibration_ms = (calibration_ms < 5000U) ? 5000U : calibration_ms;
    m->window_ms = (window_ms < 200U) ? 200U : window_ms;
    m->last_tick_ms = now_ms;
    m->rssi_mean = -90.0f;
    m->motion_thresh_z = 1.0f;
    m->live_scale = 1.0f;
    m->last_rssi = -127;
    m->state = CSI_STATE_CAL;
    clear_window(m, now_ms);
}

uint8_t csi_model_cal_percent(const csi_motion_model_t *m, uint32_t now_ms)
{
    if (!m || m->calibrated || m->calibration_ms == 0) return 100;
    uint32_t elapsed = now_ms - m->started_ms;
    if (elapsed >= m->calibration_ms) return 100;
    return (uint8_t)((elapsed * 100U) / m->calibration_ms);
}

void csi_model_add_sample(csi_motion_model_t *m, const int8_t *bytes, size_t len,
                          int8_t rssi, uint32_t now_ms, bool first_word_invalid,
                          uint8_t *vis32)
{
    if (!m || !bytes || len < 16) return;

    /* Signed int8 (imag, real) per tone; skip first 4 bytes (2 tones) when flagged invalid */
    size_t first_tone = first_word_invalid ? 2U : 0U;
    size_t total_tones = len / 2U;
    if (total_tones <= first_tone + 7U) return;

    size_t raw_tones = total_tones - first_tone;
    /* Downsample neighboring tones when > 64 (e.g., 256-byte HT40/HE captures) */
    size_t ratio = (raw_tones + CSI_MODEL_MAX_CARRIERS - 1U) / CSI_MODEL_MAX_CARRIERS;
    if (ratio < 1U) ratio = 1U;
    size_t carriers = raw_tones / ratio;
    if (carriers < 8U) return;
    if (carriers > CSI_MODEL_MAX_CARRIERS) carriers = CSI_MODEL_MAX_CARRIERS;

    float re[CSI_MODEL_MAX_CARRIERS];
    float im[CSI_MODEL_MAX_CARRIERS];
    float mag[CSI_MODEL_MAX_CARRIERS];
    float total_mag = 0.0f;

    for (size_t i = 0; i < carriers; i++) {
        float acc_re = 0.0f, acc_im = 0.0f;
        for (size_t k = 0; k < ratio; k++) {
            const int8_t *p = bytes + (first_tone + i * ratio + k) * 2U;
            acc_im += (float)p[0];
            acc_re += (float)p[1];
        }
        re[i] = acc_re / (float)ratio;
        im[i] = acc_im / (float)ratio;
        mag[i] = sqrtf(re[i] * re[i] + im[i] * im[i]);
        total_mag += mag[i];
    }
    if (total_mag < 1.0f) return;

    m->carrier_count = (uint8_t)carriers;
    m->last_rssi = rssi;
    if (m->rssi_mean < -110.0f) {
        m->rssi_mean = (float)rssi;
        m->rssi_dev = 0.0f;
    } else {
        float rssi_delta = (float)rssi - m->rssi_mean;
        m->rssi_mean += rssi_delta * 0.03f;
        m->rssi_dev  += (fabsf(rssi_delta) - m->rssi_dev) * 0.03f;
    }

    /* Normalize amplitude vector by mean magnitude to remove AGC gain steps */
    float scale = (float)carriers / total_mag;
    float norm[CSI_MODEL_MAX_CARRIERS];
    for (size_t i = 0; i < carriers; i++) {
        norm[i] = mag[i] * scale;
        m->mag_sum[i] += norm[i];
        m->mag_sq_sum[i] += norm[i] * norm[i];
    }
    m->window_samples++;

    /* Optional 32-bin amplitude profile for HUD / Web UI */
    if (vis32) {
        for (size_t b = 0; b < 32U; b++) {
            size_t idx = (b * carriers) / 32U;
            int sc = (int)(norm[idx] * 48.0f);
            if (sc > 100) sc = 100;
            if (sc < 0) sc = 0;
            vis32[b] = (uint8_t)sc;
        }
    }

    if (m->prev_carrier_count == carriers) {
        float dot = 0.0f, e_cur = 0.0f, e_prev = 0.0f;
        float temporal = 0.0f;
        float sx = 0.0f, sy = 0.0f, sxx = 0.0f, sxy = 0.0f;
        float phase_delta[CSI_MODEL_MAX_CARRIERS];

        for (size_t i = 0; i < carriers; i++) {
            dot    += norm[i] * m->prev_norm[i];
            e_cur  += norm[i] * norm[i];
            e_prev += m->prev_norm[i] * m->prev_norm[i];
            temporal += fabsf(norm[i] - m->prev_norm[i]);

            float cross = im[i] * m->prev_re[i] - re[i] * m->prev_im[i];
            float inner = re[i] * m->prev_re[i] + im[i] * m->prev_im[i];
            float delta = atan2f(cross, inner);
            phase_delta[i] = delta;

            float x = (float)i;
            sx += x;
            sy += delta;
            sxx += x * x;
            sxy += x * delta;
        }

        /* Linear detrend across carrier index removes CFO/STO common phase slope */
        float fc = (float)carriers;
        float denom = fc * sxx - sx * sx;
        float slope = (fabsf(denom) > 1e-6f) ? ((fc * sxy - sx * sy) / denom) : 0.0f;
        float intercept = (sy - slope * sx) / fc;
        float phase_energy = 0.0f;
        for (size_t i = 0; i < carriers; i++) {
            float resid = phase_delta[i] - (slope * (float)i + intercept);
            phase_energy += resid * resid;
        }

        float decorr = 0.0f;
        if (e_cur > 0.0f && e_prev > 0.0f) {
            float cos_sim = clampf_local(dot / sqrtf(e_cur * e_prev), -1.0f, 1.0f);
            decorr = 1.0f - cos_sim;
        }

        float f3[3] = {
            decorr,
            sqrtf(phase_energy / fc),
            temporal / fc,
        };
        for (size_t k = 0; k < 3; k++) {
            m->feat_sum[k] += f3[k];
            m->feat_sq_sum[k] += f3[k] * f3[k];
        }
        m->pair_samples++;

        if (!m->calibrated) {
            m->live_sum += decorr;
            m->live_count++;
        } else {
            float z = clampf_local((decorr - m->live_median) / m->live_scale, 0.0f, 10.0f);
            m->live_z += (z - m->live_z) * 0.25f;
        }
    }

    memcpy(m->prev_re, re, carriers * sizeof(float));
    memcpy(m->prev_im, im, carriers * sizeof(float));
    memcpy(m->prev_norm, norm, carriers * sizeof(float));
    m->prev_carrier_count = (uint8_t)carriers;

    /* Roll over closed windows */
    while ((uint32_t)(now_ms - m->window_started_ms) >= m->window_ms) {
        finish_window(m, m->window_started_ms + m->window_ms);
    }
}

void csi_model_tick(csi_motion_model_t *m, uint32_t now_ms,
                    uint32_t accepted, uint32_t dropped)
{
    if (!m) return;

    while ((uint32_t)(now_ms - m->window_started_ms) >= m->window_ms) {
        finish_window(m, m->window_started_ms + m->window_ms);
    }
    if (!m->calibrated && m->cal_window_count > 0 &&
        (uint32_t)(now_ms - m->started_ms) >= m->calibration_ms) {
        finish_calibration(m);
    }

    uint32_t elapsed = now_ms - m->last_tick_ms;
    if (elapsed >= 1000U) {
        uint32_t new_acc = accepted - m->prev_accepted;
        uint32_t new_drp = dropped - m->prev_dropped;
        uint32_t sps = (new_acc * 1000U) / elapsed;
        m->samples_per_sec = (uint16_t)(sps > 65535U ? 65535U : sps);
        m->prev_accepted = accepted;
        m->prev_dropped = dropped;
        m->last_tick_ms = now_ms;

        int qual = (m->samples_per_sec >= 20) ? 45
                 : (m->samples_per_sec >= 10) ? 35
                 : (m->samples_per_sec >= 5)  ? 24
                 : (m->samples_per_sec >= 2)  ? 12 : 0;
        qual += (m->rssi_mean > -75.0f) ? 20 : (m->rssi_mean > -85.0f) ? 12 : 4;
        qual += (m->rssi_dev < 3.0f)    ? 20 : (m->rssi_dev < 7.0f)    ? 12 : 3;
        uint32_t rx = new_acc + new_drp;
        if (rx > 0) {
            qual += (int)((new_acc * 15U) / rx);
            qual -= (int)((new_drp * 60U) / rx);
        }
        if (m->samples_per_sec < 2 && qual > 20) qual = 20;
        if (qual < 0) qual = 0;
        if (qual > 100) qual = 100;

        m->reliability = m->calibrated ? (uint8_t)qual
                                       : (uint8_t)(csi_model_cal_percent(m, now_ms) / 4U);

        if (!m->calibrated) {
            m->state = CSI_STATE_CAL;
        } else if (m->samples_per_sec < 2 || m->reliability < 25) {
            m->state = CSI_STATE_LOWDATA;
        } else if (m->motion_score >= CSI_MODEL_MOTION_THR) {
            if (m->motion_votes < 5) m->motion_votes++;
            m->still_votes = 0;
            m->state = (m->motion_votes >= 2) ? CSI_STATE_MOTION : CSI_STATE_POSSIBLE;
        } else {
            m->motion_votes = 0;
            if (m->still_votes < 3) m->still_votes++;
            if (m->still_votes >= 2) m->state = CSI_STATE_STILL;
            else if (m->motion_score >= CSI_MODEL_POSSIBLE_THR) m->state = CSI_STATE_POSSIBLE;
        }
    }
}
