#include "shadow_detector.h"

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
    s_gps_fix = false;
    s_cell_init = false;
    s_cell_id = 1;
#ifdef ESP_PLATFORM
    if (!s_sh_mtx) {
        s_sh_mtx = xSemaphoreCreateMutex();
    }
#endif
}

void shadow_detector_update_gps(bool has_fix, double lat_deg, double lon_deg, uint64_t now_ms)
{
    (void)now_ms;
    lock_sh();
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

static bool is_known_tracker(uint8_t kind)
{
    return kind == SHADOW_KIND_BLE_AIRTAG ||
           kind == SHADOW_KIND_BLE_SMARTTAG ||
           kind == SHADOW_KIND_BLE_TILE ||
           kind == SHADOW_KIND_BLE_FMDN;
}

static uint8_t score_device(const shadow_device_t *d, uint64_t now_ms)
{
    int score = 0;
    bool tracker = is_known_tracker(d->kind);

    if (tracker) {
        score += 25; /* Dedicated tracking beacon gets baseline attention */
    }
    if (d->distinct_cells >= 2) {
        score += 30 + (int)(d->distinct_cells - 2) * 15;
    }
    if (d->max_span_m >= 250.0f) {
        score += 25;
        if (d->max_span_m >= 800.0f) score += 15;
    }
    uint64_t dur_s = (now_ms > d->first_seen_ms) ? ((now_ms - d->first_seen_ms) / 1000ULL) : 0;
    if (tracker && dur_s >= 90 && d->seen_count >= 5) {
        score += 15;
    }
    if (d->rssi_dbm >= -62 && (d->distinct_cells >= 2 || tracker)) {
        score += 10;
    }

    if (score < 0) score = 0;
    if (score > 100) score = 100;
    return (uint8_t)score;
}

void shadow_detector_observe(uint64_t fp_id, shadow_kind_t kind,
                             const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms)
{
    if (!mac) return;
    lock_sh();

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
            /* Prefer evicting low-score oldest generic entries over trackers/suspects */
            uint64_t rank = s_devs[i].last_seen_ms + (uint64_t)s_devs[i].suspicion_score * 2000ULL;
            if (rank < oldest_ts) {
                oldest_ts = rank;
                evict_slot = i;
            }
        }
    }

    if (!d) {
        int slot = (empty_slot >= 0) ? empty_slot : evict_slot;
        d = &s_devs[slot];
        memset(d, 0, sizeof(*d));
        d->used = true;
        d->fp_id = fp_id;
        d->kind = (uint8_t)kind;
        d->first_seen_ms = now_ms;
        d->rssi_dbm = rssi_dbm;
    }

    memcpy(d->last_mac, mac, 6);
    d->rssi_dbm = (int8_t)((d->rssi_dbm * 3 + rssi_dbm) / 4);
    d->seen_count++;
    d->last_seen_ms = now_ms;

    if (s_gps_fix) {
        if (!d->has_first_pos) {
            d->has_first_pos = true;
            d->first_lat = s_cur_lat;
            d->first_lon = s_cur_lon;
            d->last_cell_id = s_cell_id;
            d->distinct_cells = 1;
        } else {
            if (s_cell_id != d->last_cell_id) {
                d->last_cell_id = s_cell_id;
                if (d->distinct_cells < 255) d->distinct_cells++;
            }
            float span = (float)fusion_haversine_m(d->first_lat, d->first_lon, s_cur_lat, s_cur_lon);
            if (span > d->max_span_m) {
                d->max_span_m = span;
            }
        }
    }

    d->suspicion_score = score_device(d, now_ms);
    unlock_sh();
}

void shadow_detector_get_snapshot(shadow_snapshot_t *out, uint64_t now_ms)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    lock_sh();
    out->current_cell_id = s_cell_id;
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
        if (is_known_tracker(s_devs[i].kind)) out->tracker_count++;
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
        default:                       return "BLE";
    }
}
