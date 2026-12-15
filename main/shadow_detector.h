#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHADOW_MAX_DEVICES 48
#define SHADOW_STALE_MS    300000ULL /* 5 minutes */

typedef enum {
    SHADOW_KIND_WIFI_PROBE   = 1,
    SHADOW_KIND_BLE_GENERIC  = 2,
    SHADOW_KIND_BLE_AIRTAG   = 3,
    SHADOW_KIND_BLE_SMARTTAG = 4,
    SHADOW_KIND_BLE_TILE     = 5,
    SHADOW_KIND_BLE_FMDN     = 6,
    /* Covert BLE TSCM surveillance signatures */
    SHADOW_KIND_BLE_META     = 7,  /* Ray-Ban Meta / Snap Spectacles recording glasses */
    SHADOW_KIND_BLE_RECORDER = 8,  /* PLAUD AI voice recorder / covert mic */
    SHADOW_KIND_BLE_SKIMMER  = 9,  /* BLE/SPP gas-pump & ATM card skimmers */
    SHADOW_KIND_BLE_FLOCK    = 10, /* Flock Safety ALPR BLE beacon */
    SHADOW_KIND_BLE_RAVEN    = 11, /* Raven acoustic / gunshot sensor */
    SHADOW_KIND_BLE_HACKER   = 12, /* Flipper Zero / pentest BLE gear */
    SHADOW_KIND_BLE_LISTENER = 13, /* Smart speakers / room microphones (Sonos, etc.) */
} shadow_kind_t;

typedef enum {
    SHADOW_OWNER_UNKNOWN  = 0,
    SHADOW_OWNER_WITH     = 1, /* Nearby owner's phone */
    SHADOW_OWNER_AWAY     = 2, /* Separated from owner (stalking risk!) */
    SHADOW_OWNER_UNPAIRED = 3, /* Unpaired / setup mode */
} shadow_owner_t;

typedef enum {
    SHADOW_CONF_LOW  = 1,
    SHADOW_CONF_MED  = 2,
    SHADOW_CONF_HIGH = 3,
} shadow_conf_t;

typedef struct {
    bool     used;
    uint64_t fp_id;           /* MAC-rotation-resistant fingerprint ID */
    uint8_t  kind;            /* shadow_kind_t */
    uint8_t  owner_state;     /* shadow_owner_t (for trackers) */
    uint8_t  confidence;      /* shadow_conf_t (1=LOW, 2=MED, 3=HIGH) */
    char     detail[16];      /* Short signature label (e.g. "RayBan-Meta", "PLAUD") */
    uint8_t  last_mac[6];
    int8_t   rssi_dbm;
    uint32_t seen_count;
    uint64_t first_seen_ms;
    uint64_t last_seen_ms;

    /* Kinematic tracking across GPS cells OR GPS-free RF Stops */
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
    uint8_t         suspect_count;      /* score >= 50 */
    uint8_t         tracker_count;      /* AirTag/SmartTag/Tile/FMDN seen */
    uint8_t         away_tracker_count; /* Trackers broadcasting AWAY from owner */
    uint8_t         tscm_count;         /* Covert TSCM devices (Meta/Recorder/Skimmer/Flock/Raven/Hacker) */
    bool            ble_spam_flood;     /* True when transient BLE spoof storm detected */
    uint16_t        ble_spam_5s;        /* New transient BLE addresses in last 5s */
    uint16_t        current_cell_id;
} shadow_snapshot_t;

void shadow_detector_init(void);

/** Update current GPS cell (increments cell ID whenever user moves >150 m). */
void shadow_detector_update_gps(bool has_fix, double lat_deg, double lon_deg, uint64_t now_ms);

/** GPS-free indoor/urban stop detection driven by RF Anchor Jaccard overlap drops. */
void shadow_detector_update_rf_stop(bool has_gps_fix, float rf_jaccard, uint8_t wifi_cnt, uint64_t now_ms);

/** Record an observed mobile Wi-Fi probe or BLE tracker/emitter (basic wrapper). */
void shadow_detector_observe(uint64_t fp_id, shadow_kind_t kind,
                             const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms);

/** Record an observed device with owner state, signature confidence, and short label. */
void shadow_detector_observe_ex(uint64_t fp_id, shadow_kind_t kind,
                                const uint8_t mac[6], int8_t rssi_dbm,
                                shadow_owner_t owner_state, shadow_conf_t confidence,
                                const char *detail, uint64_t now_ms);

/** Copy snapshot sorted with highest-suspicion / AWAY trackers / TSCM hits first. */
void shadow_detector_get_snapshot(shadow_snapshot_t *out, uint64_t now_ms);

const char *shadow_kind_name(uint8_t kind);
const char *shadow_owner_name(uint8_t owner_state);
const char *shadow_conf_name(uint8_t conf);

#ifdef __cplusplus
}
#endif
