#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RF_MAX_ANCHORS       64
#define RF_ED_CHANNELS       16  /* IEEE 802.15.4 channels 11..26 (2405..2480 MHz) */
#define RF_ANCHOR_STALE_MS   30000ULL

typedef enum {
    RF_ANCHOR_WIFI_BSSID  = 1,
    RF_ANCHOR_IEEE154_PAN = 2,
    RF_ANCHOR_BLE_STATIC  = 3,
} rf_anchor_type_t;

typedef struct {
    uint64_t id;           /* Wi-Fi: 48-bit BSSID | 802.15.4: (pan_id<<16)|src_short */
    uint8_t  type;         /* rf_anchor_type_t */
    uint8_t  channel;
    int8_t   rssi_dbm;
    bool     is_wifi6_he;  /* True if Wi-Fi 6 HE IE observed */
    uint32_t seen_count;
    uint64_t last_seen_ms;
} rf_anchor_t;

typedef struct {
    rf_anchor_t anchors[RF_MAX_ANCHORS];
    uint8_t     anchor_count;
    uint8_t     wifi_count;
    uint8_t     wifi6_count;
    uint8_t     ieee154_count;
    uint8_t     ble_count;

    /* 16-channel 2.4 GHz Energy Detection spectrum (ch 11..26) */
    int8_t      ed_dbm[RF_ED_CHANNELS];
    float       ed_baseline_dbm[RF_ED_CHANNELS];
    bool        ed_baseline_ready;
    float       ed_mean_delta_db;
    int8_t      ed_peak_dbm;
    uint8_t     ed_elevated_channels;
    uint32_t    ed_sweeps;
    uint32_t    ieee154_frames;
    uint32_t    wifi_frames;
} rf_snapshot_t;

#ifdef ESP_PLATFORM
#include "esp_err.h"

/** Initialize Wi-Fi (APSTA or STA) promiscuous capture + IEEE 802.15.4 ED & sniffer. */
esp_err_t rf_scanner_init(bool start_softap);

/** Enable or disable the Tactical Web UI SoftAP at runtime. */
esp_err_t rf_scanner_set_softap(bool enable);

/** Check whether SoftAP is currently enabled. */
bool rf_scanner_is_softap_enabled(void);

/** Thread-safe snapshot of current RF anchors and 16-channel ED floor. */
void rf_scanner_get_snapshot(rf_snapshot_t *out);

/** Ingest a static BLE device into the multi-radio RF Anchor Table. */
void rf_scanner_ingest_ble_anchor(uint64_t id, int8_t rssi_dbm, uint64_t now_ms);

#endif /* ESP_PLATFORM */

/**
 * Pure-C helper: compute Jaccard similarity (0.0 .. 1.0) between two RF anchor sets.
 * Only anchors active within their snapshot are compared.
 */
float rf_anchor_jaccard(const uint64_t *set_a, uint8_t count_a,
                        const uint64_t *set_b, uint8_t count_b,
                        uint8_t *out_shared);

#ifdef __cplusplus
}
#endif
