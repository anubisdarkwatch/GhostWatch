#include "rf_zones.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "fusion_engine.h"
#include "nvs.h"

static const char *TAG = "rf_zones";
static const char *NVS_NS = "ss_zones";
static const char *NVS_KEY = "zones_v1";

static SemaphoreHandle_t s_mtx = NULL;
static rf_zone_entry_t   s_zones[RF_ZONE_MAX];

static esp_err_t persist_locked(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, NVS_KEY, s_zones, sizeof(s_zones));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t rf_zones_init(void)
{
    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutex();
    }
    memset(s_zones, 0, sizeof(s_zones));

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_zones);
        esp_err_t err = nvs_get_blob(h, NVS_KEY, s_zones, &sz);
        nvs_close(h);
        if (err == ESP_OK && sz == sizeof(s_zones)) {
            uint8_t cnt = 0;
            for (int i = 0; i < RF_ZONE_MAX; i++) {
                if (s_zones[i].used) {
                    s_zones[i].name[RF_ZONE_NAME_LEN - 1] = '\0';
                    if (s_zones[i].anchor_count > RF_ZONE_MAX_ANCHORS) {
                        s_zones[i].anchor_count = RF_ZONE_MAX_ANCHORS;
                    }
                    cnt++;
                }
            }
            ESP_LOGI(TAG, "Loaded %u saved RF Fingerprint Zone(s) from NVS", cnt);
            return ESP_OK;
        }
    }
    ESP_LOGI(TAG, "RF Fingerprint Zones ready (0 saved zones)");
    return ESP_OK;
}

/* Extract up to RF_ZONE_MAX_ANCHORS strongest anchors from snapshot */
static uint8_t extract_top_anchors(const rf_snapshot_t *rf, uint64_t out[RF_ZONE_MAX_ANCHORS])
{
    if (!rf || rf->anchor_count == 0) return 0;

    uint8_t idx[RF_MAX_ANCHORS];
    uint8_t n = rf->anchor_count;
    if (n > RF_MAX_ANCHORS) n = RF_MAX_ANCHORS;
    for (uint8_t i = 0; i < n; i++) idx[i] = i;

    /* Partial selection sort for strongest RSSI anchors */
    uint8_t take = (n < RF_ZONE_MAX_ANCHORS) ? n : RF_ZONE_MAX_ANCHORS;
    for (uint8_t i = 0; i < take; i++) {
        uint8_t best = i;
        for (uint8_t j = i + 1; j < n; j++) {
            if (rf->anchors[idx[j]].rssi_dbm > rf->anchors[idx[best]].rssi_dbm) {
                best = j;
            }
        }
        uint8_t tmp = idx[i];
        idx[i] = idx[best];
        idx[best] = tmp;
        out[i] = rf->anchors[idx[i]].id;
    }
    return take;
}

esp_err_t rf_zones_save(const char *name, const rf_snapshot_t *rf,
                        bool has_gps, double lat_deg, double lon_deg)
{
    if (!name || !name[0] || !rf) return ESP_ERR_INVALID_ARG;
    uint64_t ids[RF_ZONE_MAX_ANCHORS];
    uint8_t cnt = extract_top_anchors(rf, ids);
    if (cnt < 2) {
        ESP_LOGW(TAG, "Need at least 2 RF anchors to save zone '%s' (have %u)", name, cnt);
        return ESP_ERR_INVALID_STATE;
    }

    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    /* Reuse matching name slot, or first free slot, or overwrite last slot */
    int slot = -1;
    for (int i = 0; i < RF_ZONE_MAX; i++) {
        if (s_zones[i].used && strcasecmp(s_zones[i].name, name) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < RF_ZONE_MAX; i++) {
            if (!s_zones[i].used) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) slot = RF_ZONE_MAX - 1;

    rf_zone_entry_t *z = &s_zones[slot];
    memset(z, 0, sizeof(*z));
    z->used = true;
    /* Sanitize name: alphanumeric/_/- only so UART CSV stays clean */
    size_t j = 0;
    for (size_t i = 0; name[i] && j < RF_ZONE_NAME_LEN - 1; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            z->name[j++] = c;
        }
    }
    if (j == 0) strncpy(z->name, "ZONE", RF_ZONE_NAME_LEN - 1);
    z->name[j] = '\0';
    z->anchor_count = cnt;
    memcpy(z->anchors, ids, cnt * sizeof(uint64_t));
    z->has_gps = has_gps;
    z->lat_deg = lat_deg;
    z->lon_deg = lon_deg;

    esp_err_t err = persist_locked();
    xSemaphoreGive(s_mtx);

    ESP_LOGI(TAG, "Saved RF Zone '%s' (%u anchors, gps=%s)", z->name, cnt, has_gps ? "YES" : "NO");
    return err;
}

esp_err_t rf_zones_save_auto(const rf_snapshot_t *rf,
                             bool has_gps, double lat_deg, double lon_deg,
                             char *out_name, size_t out_len)
{
    char auto_name[RF_ZONE_NAME_LEN] = "ZONE1";
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        for (int n = 1; n <= RF_ZONE_MAX; n++) {
            snprintf(auto_name, sizeof(auto_name), "ZONE%d", n);
            bool exists = false;
            for (int i = 0; i < RF_ZONE_MAX; i++) {
                if (s_zones[i].used && strcasecmp(s_zones[i].name, auto_name) == 0) {
                    exists = true;
                    break;
                }
            }
            if (!exists) break;
        }
        xSemaphoreGive(s_mtx);
    }
    if (out_name && out_len > 0) {
        strncpy(out_name, auto_name, out_len - 1);
        out_name[out_len - 1] = '\0';
    }
    return rf_zones_save(auto_name, rf, has_gps, lat_deg, lon_deg);
}

esp_err_t rf_zones_delete(const char *name)
{
    if (!name || !name[0]) return ESP_ERR_INVALID_ARG;
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    bool found = false;
    for (int i = 0; i < RF_ZONE_MAX; i++) {
        if (s_zones[i].used && strcasecmp(s_zones[i].name, name) == 0) {
            memset(&s_zones[i], 0, sizeof(s_zones[i]));
            found = true;
            break;
        }
    }
    esp_err_t err = found ? persist_locked() : ESP_ERR_NOT_FOUND;
    xSemaphoreGive(s_mtx);
    return err;
}

esp_err_t rf_zones_clear_all(void)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    memset(s_zones, 0, sizeof(s_zones));
    esp_err_t err = persist_locked();
    xSemaphoreGive(s_mtx);
    return err;
}

void rf_zones_evaluate(const rf_snapshot_t *rf, bool has_gps,
                       double lat_deg, double lon_deg,
                       rf_zone_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!rf || !s_mtx) return;

    uint64_t cur_ids[RF_MAX_ANCHORS];
    uint8_t cur_n = rf->anchor_count;
    if (cur_n > RF_MAX_ANCHORS) cur_n = RF_MAX_ANCHORS;
    for (uint8_t i = 0; i < cur_n; i++) {
        cur_ids[i] = rf->anchors[i].id;
    }

    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(40)) != pdTRUE) return;

    int best_idx = -1;
    uint8_t best_pct = 0;

    for (int i = 0; i < RF_ZONE_MAX; i++) {
        if (!s_zones[i].used) continue;
        const rf_zone_entry_t *z = &s_zones[i];
        uint8_t shared = 0;
        for (uint8_t a = 0; a < z->anchor_count; a++) {
            for (uint8_t b = 0; b < cur_n; b++) {
                if (z->anchors[a] == cur_ids[b]) {
                    shared++;
                    break;
                }
            }
        }
        /* Recall against the saved zone's top anchors (resilient when new mobile devices enter/leave) */
        uint8_t pct = (z->anchor_count > 0) ? (uint8_t)((shared * 100U) / z->anchor_count) : 0;
        uint8_t slot = out->zone_count;
        if (slot < RF_ZONE_MAX) {
            strncpy(out->names[slot], z->name, RF_ZONE_NAME_LEN - 1);
            out->scores[slot] = pct;
            out->zone_count++;
        }
        if (pct > best_pct && shared >= 2) {
            best_pct = pct;
            best_idx = i;
        }
    }

    if (best_idx >= 0 && best_pct >= 35) {
        const rf_zone_entry_t *bz = &s_zones[best_idx];
        out->matched = true;
        strncpy(out->matched_name, bz->name, RF_ZONE_NAME_LEN - 1);
        out->match_pct = best_pct;

        /* Cold-boot GPS spoofing catch: RF environment matches saved zone >= 50%,
         * yet live GPS claims we are >300 m away from that zone's saved coordinates! */
        if (has_gps && bz->has_gps && best_pct >= 50) {
            double dist = fusion_haversine_m(bz->lat_deg, bz->lon_deg, lat_deg, lon_deg);
            if (dist > 300.0) {
                out->gps_conflict = true;
                out->gps_conflict_m = (float)dist;
            }
        }
    }

    xSemaphoreGive(s_mtx);
}
