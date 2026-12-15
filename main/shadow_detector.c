#include "shadow_detector.h"

#include <stdio.h>
#include <string.h>
#include "fusion_engine.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t s_sh_mtx = NULL;
#endif

static shadow_device_t s_devs[SHADOW_MAX_DEVICES];
static bool     s_gps_fix = false;
static double   s_cur_lat = 0.0;
static double   s_cur_lon = 0.0;
static bool     s_cell_init = false;
static double   s_cell_lat = 0.0;
static double   s_cell_lon = 0.0;
static uint16_t s_cell_id = 1;

/* GPS-free RF Stop detector state */
static uint8_t  s_low_jacc_ticks = 0;
static uint64_t s_last_rf_stop_ms = 0;

/* BLE Spam Flood Suppressor (rolling 5-second transient new-address counter) */
#define SPAM_RING_BUCKETS 5
static uint16_t s_spam_buckets[SPAM_RING_BUCKETS];
static uint32_t s_spam_sec = 0;
static uint16_t s_spam_5s = 0;
static bool     s_spam_flood = false;

static void lock_sh(void)
{
#ifdef ESP_PLATFORM
    if (s_sh_mtx) xSemaphoreTake(s_sh_mtx, pdMS_TO_TICKS(30));
#endif
}

static void unlock_sh(void)
{
#ifdef ESP_PLATFORM
    if (s_sh_mtx) xSemaphoreGive(s_sh_mtx);
#endif
}

void shadow_detector_init(void)
{
    memset(s_devs, 0, sizeof(s_devs));
    memset(s_spam_buckets, 0, sizeof(s_spam_buckets));
    s_gps_fix = false;
    s_cell_init = false;
    s_cell_id = 1;
    s_low_jacc_ticks = 0;
    s_last_rf_stop_ms = 0;
    s_spam_sec = 0;
    s_spam_5s = 0;
    s_spam_flood = false;
#ifdef ESP_PLATFORM
    if (!s_sh_mtx) {
        s_sh_mtx = xSemaphoreCreateMutex();
    }
#endif
}

static void spam_advance_locked(uint64_t now_ms)
{
    uint32_t sec = (uint32_t)(now_ms / 1000ULL);
    if (s_spam_sec == 0) {
        s_spam_sec = sec;
        return;
    }
    if (sec > s_spam_sec) {
        uint32_t diff = sec - s_spam_sec;
        if (diff >= SPAM_RING_BUCKETS) {
            memset(s_spam_buckets, 0, sizeof(s_spam_buckets));
        } else {
            for (uint32_t k = 1; k <= diff; k++) {
                s_spam_buckets[(s_spam_sec + k) % SPAM_RING_BUCKETS] = 0;
            }
        }
        s_spam_sec = sec;
    }
    uint32_t sum = 0;
    for (int i = 0; i < SPAM_RING_BUCKETS; i++) sum += s_spam_buckets[i];
    s_spam_5s = (uint16_t)(sum > 65535U ? 65535U : sum);
    s_spam_flood = (s_spam_5s >= 18U);
}

void shadow_detector_update_gps(bool has_fix, double lat_deg, double lon_deg, uint64_t now_ms)
{
    lock_sh();
    spam_advance_locked(now_ms);
    s_gps_fix = has_fix;
    if (has_fix) {
        s_cur_lat = lat_deg;
        s_cur_lon = lon_deg;
        if (!s_cell_init) {
            s_cell_init = true;
            s_cell_lat = lat_deg;
            s_cell_lon = lon_deg;
            s_cell_id = 1;
        } else {
            double moved = fusion_haversine_m(s_cell_lat, s_cell_lon, lat_deg, lon_deg);
            if (moved >= 150.0) {
                s_cell_id++;
                s_cell_lat = lat_deg;
                s_cell_lon = lon_deg;
            }
        }
    }
    unlock_sh();
}

void shadow_detector_update_rf_stop(bool has_gps_fix, float rf_jaccard, uint8_t wifi_cnt, uint64_t now_ms)
{
    /* When GPS is unavailable, detect physical location changes ("RF Stops") whenever
     * the ambient Wi-Fi BSSID neighborhood drops below 25% Jaccard overlap for >= 8s. */
    if (has_gps_fix || wifi_cnt < 4) return;
    lock_sh();
    if (rf_jaccard < 0.25f) {
        if (s_low_jacc_ticks < 255) s_low_jacc_ticks++;
        if (s_low_jacc_ticks >= 8 &&
            (s_last_rf_stop_ms == 0 || (now_ms > s_last_rf_stop_ms && (now_ms - s_last_rf_stop_ms) >= 45000ULL))) {
            s_cell_id++;
            s_last_rf_stop_ms = now_ms;
            s_low_jacc_ticks = 0;
        }
    } else {
        s_low_jacc_ticks = 0;
    }
    unlock_sh();
}

static bool is_known_tracker(uint8_t kind)
{
    return kind == SHADOW_KIND_BLE_AIRTAG ||
           kind == SHADOW_KIND_BLE_SMARTTAG ||
           kind == SHADOW_KIND_BLE_TILE ||
           kind == SHADOW_KIND_BLE_FMDN;
}

static bool is_tscm_surveillance(uint8_t kind)
{
    return kind == SHADOW_KIND_BLE_META ||
           kind == SHADOW_KIND_BLE_RECORDER ||
           kind == SHADOW_KIND_BLE_SKIMMER ||
           kind == SHADOW_KIND_BLE_FLOCK ||
           kind == SHADOW_KIND_BLE_RAVEN ||
           kind == SHADOW_KIND_BLE_HACKER;
}

static uint8_t score_device(const shadow_device_t *d, uint64_t now_ms)
{
    int score = 0;
    bool tracker = is_known_tracker(d->kind);
    bool tscm = is_tscm_surveillance(d->kind);

    if (tscm) {
        /* High-confidence covert surveillance gear scores immediately */
        score += (d->confidence == SHADOW_CONF_HIGH) ? 72
               : (d->confidence == SHADOW_CONF_MED)  ? 52 : 30;
    } else if (d->kind == SHADOW_KIND_BLE_LISTENER) {
        score += (d->rssi_dbm >= -68) ? 35 : 20;
    }

    if (tracker) {
        score += 22;
        if (d->owner_state == SHADOW_OWNER_AWAY) {
            score += 32; /* Separated from owner — primary stalking indicator! */
        } else if (d->owner_state == SHADOW_OWNER_UNPAIRED) {
            score += 12;
        }
    }

    if (d->distinct_cells >= 2) {
        score += 30 + (int)(d->distinct_cells - 2) * 16;
    }
    if (d->max_span_m >= 250.0f) {
        score += 25;
        if (d->max_span_m >= 800.0f) score += 15;
    }
    uint64_t dur_s = (now_ms > d->first_seen_ms) ? ((now_ms - d->first_seen_ms) / 1000ULL) : 0;
    if (tracker && dur_s >= 90 && d->seen_count >= 5) {
        score += 15;
    }
    if (d->rssi_dbm >= -62 && (d->distinct_cells >= 2 || tracker || tscm)) {
        score += 10;
    }

    if (score < 0) score = 0;
    if (score > 100) score = 100;
    return (uint8_t)score;
}

void shadow_detector_observe_ex(uint64_t fp_id, shadow_kind_t kind,
                                const uint8_t mac[6], int8_t rssi_dbm,
                                shadow_owner_t owner_state, shadow_conf_t confidence,
                                const char *detail, uint64_t now_ms)
{
    if (!mac) return;
    lock_sh();
    spam_advance_locked(now_ms);

    shadow_device_t *d = NULL;
    int empty_slot = -1;
    int evict_slot = 0;
    uint64_t oldest_ts = UINT64_MAX;

    for (int i = 0; i < SHADOW_MAX_DEVICES; i++) {
        if (s_devs[i].used && s_devs[i].fp_id == fp_id) {
            d = &s_devs[i];
            break;
        }
        if (!s_devs[i].used && empty_slot < 0) {
            empty_slot = i;
        } else if (s_devs[i].used) {
            /* Never let transient low-score spam evict TSCM hits or confirmed trackers */
            uint64_t bonus = (uint64_t)s_devs[i].suspicion_score * 3000ULL;
            if (is_tscm_surveillance(s_devs[i].kind)) bonus += 180000ULL;
            uint64_t rank = s_devs[i].last_seen_ms + bonus;
            if (rank < oldest_ts) {
                oldest_ts = rank;
                evict_slot = i;
            }
        }
    }

    if (!d) {
        /* Track rapid brand-new BLE tracker/generic MAC floods (Flipper / AppleJuice spam) */
        if (kind == SHADOW_KIND_BLE_AIRTAG || kind == SHADOW_KIND_BLE_GENERIC) {
            s_spam_buckets[s_spam_sec % SPAM_RING_BUCKETS]++;
            spam_advance_locked(now_ms);
            if (s_spam_flood && empty_slot < 0) {
                /* Drop transient spam floods when table is full so real devices stay intact */
                unlock_sh();
                return;
            }
        }

        int slot = (empty_slot >= 0) ? empty_slot : evict_slot;
        d = &s_devs[slot];
        memset(d, 0, sizeof(*d));
        d->used = true;
        d->fp_id = fp_id;
        d->kind = (uint8_t)kind;
        d->owner_state = (uint8_t)owner_state;
        d->confidence = (uint8_t)(confidence ? confidence : SHADOW_CONF_MED);
        if (detail && detail[0]) {
            snprintf(d->detail, sizeof(d->detail), "%.15s", detail);
        }
        d->first_seen_ms = now_ms;
        d->rssi_dbm = rssi_dbm;
        d->last_cell_id = s_cell_id;
        d->distinct_cells = 1;
    } else {
        /* Preserve highest confidence and upgrade owner_state if decoded */
        if (confidence > d->confidence) d->confidence = (uint8_t)confidence;
        if (owner_state != SHADOW_OWNER_UNKNOWN) d->owner_state = (uint8_t)owner_state;
        if (detail && detail[0] && !d->detail[0]) {
            snprintf(d->detail, sizeof(d->detail), "%.15s", detail);
        }
    }

    memcpy(d->last_mac, mac, 6);
    d->rssi_dbm = (int8_t)((d->rssi_dbm * 3 + rssi_dbm) / 4);
    d->seen_count++;
    d->last_seen_ms = now_ms;

    /* Count distinct cells from EITHER GPS >150m movement OR GPS-free RF Stops! */
    if (s_cell_id != d->last_cell_id) {
        d->last_cell_id = s_cell_id;
        if (d->distinct_cells < 255) d->distinct_cells++;
    }

    if (s_gps_fix) {
        if (!d->has_first_pos) {
            d->has_first_pos = true;
            d->first_lat = s_cur_lat;
            d->first_lon = s_cur_lon;
        } else {
            float span = (float)fusion_haversine_m(d->first_lat, d->first_lon, s_cur_lat, s_cur_lon);
            if (span > d->max_span_m) {
                d->max_span_m = span;
            }
        }
    }

    d->suspicion_score = score_device(d, now_ms);
    unlock_sh();
}

void shadow_detector_observe(uint64_t fp_id, shadow_kind_t kind,
                             const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms)
{
    shadow_detector_observe_ex(fp_id, kind, mac, rssi_dbm,
                               SHADOW_OWNER_UNKNOWN, SHADOW_CONF_MED, NULL, now_ms);
}

void shadow_detector_get_snapshot(shadow_snapshot_t *out, uint64_t now_ms)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    lock_sh();
    spam_advance_locked(now_ms);
    out->current_cell_id = s_cell_id;
    out->ble_spam_flood = s_spam_flood;
    out->ble_spam_5s = s_spam_5s;

    for (int i = 0; i < SHADOW_MAX_DEVICES; i++) {
        if (!s_devs[i].used) continue;
        if (now_ms > s_devs[i].last_seen_ms &&
            (now_ms - s_devs[i].last_seen_ms) > SHADOW_STALE_MS) {
            s_devs[i].used = false;
            continue;
        }
        s_devs[i].suspicion_score = score_device(&s_devs[i], now_ms);
        out->devices[out->count++] = s_devs[i];
        if (s_devs[i].suspicion_score >= 50) out->suspect_count++;
        if (is_known_tracker(s_devs[i].kind)) {
            out->tracker_count++;
            if (s_devs[i].owner_state == SHADOW_OWNER_AWAY) out->away_tracker_count++;
        }
        if (is_tscm_surveillance(s_devs[i].kind)) out->tscm_count++;
    }
    unlock_sh();

    /* Insertion sort: highest suspicion score first, then strongest RSSI */
    for (int i = 1; i < out->count; i++) {
        shadow_device_t key = out->devices[i];
        int j = i - 1;
        while (j >= 0 && (out->devices[j].suspicion_score < key.suspicion_score ||
                         (out->devices[j].suspicion_score == key.suspicion_score &&
                          out->devices[j].rssi_dbm < key.rssi_dbm))) {
            out->devices[j + 1] = out->devices[j];
            j--;
        }
        out->devices[j + 1] = key;
    }
}

const char *shadow_kind_name(uint8_t kind)
{
    switch (kind) {
        case SHADOW_KIND_WIFI_PROBE:   return "WiFi-Probe";
        case SHADOW_KIND_BLE_AIRTAG:   return "AirTag/FindMy";
        case SHADOW_KIND_BLE_SMARTTAG: return "SmartTag";
        case SHADOW_KIND_BLE_TILE:     return "Tile";
        case SHADOW_KIND_BLE_FMDN:     return "Google-FMDN";
        case SHADOW_KIND_BLE_META:     return "META-Glasses";
        case SHADOW_KIND_BLE_RECORDER: return "AI-Recorder";
        case SHADOW_KIND_BLE_SKIMMER:  return "BLE-Skimmer";
        case SHADOW_KIND_BLE_FLOCK:    return "Flock-ALPR";
        case SHADOW_KIND_BLE_RAVEN:    return "Raven-Sensor";
        case SHADOW_KIND_BLE_HACKER:   return "Pentest-BLE";
        case SHADOW_KIND_BLE_LISTENER: return "Smart-Mic";
        default:                       return "BLE";
    }
}

const char *shadow_owner_name(uint8_t owner_state)
{
    switch (owner_state) {
        case SHADOW_OWNER_WITH:     return "WITH OWNER";
        case SHADOW_OWNER_AWAY:     return "AWAY!";
        case SHADOW_OWNER_UNPAIRED: return "UNPAIRED";
        default:                    return "-";
    }
}

const char *shadow_conf_name(uint8_t conf)
{
    switch (conf) {
        case SHADOW_CONF_HIGH: return "HIGH";
        case SHADOW_CONF_MED:  return "MED";
        default:               return "LOW";
    }
}
