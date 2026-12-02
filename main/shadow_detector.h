#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHADOW_MAX_DEVICES 40
#define SHADOW_STALE_MS    300000ULL /* 5 minutes */

typedef enum {
    SHADOW_KIND_WIFI_PROBE   = 1,
    SHADOW_KIND_BLE_GENERIC  = 2,
    SHADOW_KIND_BLE_AIRTAG   = 3,
    SHADOW_KIND_BLE_SMARTTAG = 4,
    SHADOW_KIND_BLE_TILE     = 5,
    SHADOW_KIND_BLE_FMDN     = 6,
} shadow_kind_t;

typedef struct {
    bool     used;
    uint64_t fp_id;           /* MAC-rotation-resistant fingerprint ID */
    uint8_t  kind;            /* shadow_kind_t */
    uint8_t  last_mac[6];
    int8_t   rssi_dbm;
    uint32_t seen_count;
    uint64_t first_seen_ms;
    uint64_t last_seen_ms;

    /* Kinematic tracking across GPS cells */
    bool     has_first_pos;
    double   first_lat;
    double   first_lon;
    uint16_t last_cell_id;
    uint8_t  distinct_cells;
    float    max_span_m;
    uint8_t  suspicion_score; /* 0..100 */
} shadow_device_t;

typedef struct {
    shadow_device_t devices[SHADOW_MAX_DEVICES];
    uint8_t         count;
    uint8_t         suspect_count; /* score >= 50 */
    uint8_t         tracker_count; /* AirTag/SmartTag/Tile/FMDN seen */
    uint16_t        current_cell_id;
} shadow_snapshot_t;

void shadow_detector_init(void);

/** Update current GPS cell (increments cell ID whenever user moves >150 m). */
void shadow_detector_update_gps(bool has_fix, double lat_deg, double lon_deg, uint64_t now_ms);

/** Record an observed mobile Wi-Fi probe or BLE tracker/emitter. */
void shadow_detector_observe(uint64_t fp_id, shadow_kind_t kind,
                             const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms);

/** Copy snapshot sorted with highest-suspicion / known trackers first. */
void shadow_detector_get_snapshot(shadow_snapshot_t *out, uint64_t now_ms);

const char *shadow_kind_name(uint8_t kind);

#ifdef __cplusplus
}
#endif
