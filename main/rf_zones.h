#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "rf_scanner.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RF_ZONE_MAX          8
#define RF_ZONE_NAME_LEN     16
#define RF_ZONE_MAX_ANCHORS  24

typedef struct {
    bool     used;
    char     name[RF_ZONE_NAME_LEN];
    uint8_t  anchor_count;
    uint64_t anchors[RF_ZONE_MAX_ANCHORS];
    bool     has_gps;
    double   lat_deg;
    double   lon_deg;
} rf_zone_entry_t;

typedef struct {
    uint8_t  zone_count;
    bool     matched;
    char     matched_name[RF_ZONE_NAME_LEN];
    uint8_t  match_pct;          /* 0..100% overlap with best saved zone */
    bool     gps_conflict;       /* Matched saved RF zone, but live GPS >300 m away */
    float    gps_conflict_m;     /* Distance from saved zone GPS coords */
    char     names[RF_ZONE_MAX][RF_ZONE_NAME_LEN];
    uint8_t  scores[RF_ZONE_MAX]; /* Live match % for each saved zone */
} rf_zone_snapshot_t;

/** Load saved RF Fingerprint Zones from NVS. */
esp_err_t rf_zones_init(void);

/** Save (or overwrite by name) current ambient RF anchors + optional GPS into NVS. */
esp_err_t rf_zones_save(const char *name, const rf_snapshot_t *rf,
                        bool has_gps, double lat_deg, double lon_deg);

/** Save using an auto-generated name (ZONE1..ZONE8). Returns assigned name in out_name if non-NULL. */
esp_err_t rf_zones_save_auto(const rf_snapshot_t *rf,
                             bool has_gps, double lat_deg, double lon_deg,
                             char *out_name, size_t out_len);

/** Delete a saved zone by name (case-insensitive) and persist to NVS. */
esp_err_t rf_zones_delete(const char *name);

/** Clear all saved zones from RAM and NVS. */
esp_err_t rf_zones_clear_all(void);

/** Evaluate current RF anchors + optional live GPS against saved zones. */
void rf_zones_evaluate(const rf_snapshot_t *rf, bool has_gps,
                       double lat_deg, double lon_deg,
                       rf_zone_snapshot_t *out);

#ifdef __cplusplus
}
#endif
