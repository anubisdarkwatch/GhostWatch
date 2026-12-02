#include "ble_scanner.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cam_foxhunt.h"
#include "drone_rid.h"
#include "rf_scanner.h"
#include "shadow_detector.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

static const char *TAG = "ble_scan";
static volatile bool s_ble_active = false;
static volatile uint32_t s_ble_frames = 0;

static uint64_t now_ms_u64(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static uint64_t addr_to_u64(const uint8_t mac[6])
{
    return (0xB1E0000000000000ULL) |
           ((uint64_t)mac[0] << 40) | ((uint64_t)mac[1] << 32) |
           ((uint64_t)mac[2] << 24) | ((uint64_t)mac[3] << 16) |
           ((uint64_t)mac[4] << 8)  | (uint64_t)mac[5];
}

/* Simple FNV-1a 32-bit hash for fingerprinting BLE payloads across MAC rotations */
static uint32_t fnv1a_32(const uint8_t *data, size_t len)
{
    uint32_t h = 2166136261U;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619U;
    }
    return h;
}

static void parse_adv_payload(const uint8_t addr[6], uint8_t addr_type,
                              const uint8_t *data, uint8_t len, int8_t rssi)
{
    uint64_t now = now_ms_u64();
    s_ble_frames++;

    shadow_kind_t tracker_kind = SHADOW_KIND_BLE_GENERIC;
    uint32_t fp_hash = 0;
    bool is_public_static = (addr_type == BLE_ADDR_PUBLIC);

    /* Walk BLE AD structures: [len][type][payload...] */
    size_t pos = 0;
    while (pos + 2 <= len) {
        uint8_t ad_len = data[pos];
        if (ad_len == 0 || pos + 1 + ad_len > len) break;
        uint8_t ad_type = data[pos + 1];
        const uint8_t *ad_val = &data[pos + 2];
        uint8_t val_len = (uint8_t)(ad_len - 1);

        if (ad_type == 0x16 && val_len >= 4) {
            /* Service Data - 16-bit UUID (little endian) */
            uint16_t uuid16 = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (uuid16 == 0xFFFA && ad_val[2] == 0x0D && val_len >= 29) {
                /* ASTM F3411 Drone Remote ID: [0xFA, 0xFF][0x0D][msg_counter][25B+ ODID] */
                drone_rid_feed_odid(addr, &ad_val[4], (size_t)(val_len - 4), rssi, 1, now);
            } else if (uuid16 == 0xFEED) {
                tracker_kind = SHADOW_KIND_BLE_TILE;
                fp_hash = fnv1a_32(ad_val, val_len > 10 ? 10 : val_len);
            } else if (uuid16 == 0xFD5A) {
                tracker_kind = SHADOW_KIND_BLE_SMARTTAG;
                fp_hash = fnv1a_32(ad_val, val_len > 12 ? 12 : val_len);
            } else if (uuid16 == 0xFEAA) {
                tracker_kind = SHADOW_KIND_BLE_FMDN;
                fp_hash = fnv1a_32(ad_val, val_len > 12 ? 12 : val_len);
            }
        } else if (ad_type == 0xFF && val_len >= 4) {
            /* Manufacturer Specific Data */
            uint16_t mfg = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (mfg == 0x004C && ad_val[2] == 0x12 && val_len >= 5) {
                /* Apple FindMy / AirTag offline finding payload (type 0x12) */
                tracker_kind = SHADOW_KIND_BLE_AIRTAG;
                /* Use stable prefix bytes (public key prefix) so we identify the exact tag */
                fp_hash = fnv1a_32(&ad_val[2], val_len - 2 > 10 ? 10 : (size_t)(val_len - 2));
            }
        }

        pos += 1 + ad_len;
    }

    /* Feed active Foxhunt Geiger counter for BLE trackers/emitters too */
    cam_foxhunt_observe_ble(addr, rssi, now);

    /* Static public BLE devices (or strong non-tracker beacons) enrich the RF Anchor Table */
    if (is_public_static && tracker_kind == SHADOW_KIND_BLE_GENERIC && rssi >= -85) {
        rf_scanner_ingest_ble_anchor(addr_to_u64(addr), rssi, now);
    }

    /* Feed known trackers (AirTag/Tile/SmartTag/FMDN) and strong BLE emitters to RF Shadow detector */
    if (tracker_kind != SHADOW_KIND_BLE_GENERIC || rssi >= -78) {
        uint64_t fp_id = (fp_hash != 0)
            ? (((uint64_t)tracker_kind << 48) | (uint64_t)fp_hash)
            : addr_to_u64(addr);
        shadow_detector_observe(fp_id, tracker_kind, addr, rssi, now);
    }
}

static int ble_gap_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type == BLE_GAP_EVENT_DISC) {
        parse_adv_payload(event->disc.addr.val, event->disc.addr.type,
                          event->disc.data, event->disc.length_data, event->disc.rssi);
    }
#if CONFIG_BT_NIMBLE_EXT_ADV
    else if (event->type == BLE_GAP_EVENT_EXT_DISC) {
        parse_adv_payload(event->ext_disc.addr.val, event->ext_disc.addr.type,
                          event->ext_disc.data, event->ext_disc.length_data, event->ext_disc.rssi);
    }
#endif
    return 0;
}

static void start_ble_discovery(void)
{
    uint8_t own_addr_type = BLE_OWN_ADDR_PUBLIC;
    ble_hs_id_infer_auto(0, &own_addr_type);

#if CONFIG_BT_NIMBLE_EXT_ADV
    /* Dual-PHY extended passive scan: 1M PHY + Long-Range Coded PHY (for ASTM F3411 Drone RID!) */
    struct ble_gap_ext_disc_params uncoded = {
        .itvl = 320,   /* 200 ms */
        .window = 48,  /* 30 ms — coexistence-friendly with Wi-Fi SoftAP + 802.15.4 */
        .passive = 1,
    };
    struct ble_gap_ext_disc_params coded = {
        .itvl = 320,
        .window = 48,
        .passive = 1,
    };
    int rc = ble_gap_ext_disc(own_addr_type, 0, 0, 0, 0, 0, &uncoded, &coded, ble_gap_cb, NULL);
    if (rc == 0) {
        s_ble_active = true;
        ESP_LOGI(TAG, "BLE 5.0 Extended Passive Observer active (1M + Coded PHY)");
        return;
    }
    ESP_LOGW(TAG, "ble_gap_ext_disc failed (%d), falling back to legacy scan", rc);
#endif

    struct ble_gap_disc_params dp = {
        .itvl = 320,
        .window = 48,
        .passive = 1,
        .filter_duplicates = 0,
    };
    int rc2 = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &dp, ble_gap_cb, NULL);
    if (rc2 == 0) {
        s_ble_active = true;
        ESP_LOGI(TAG, "BLE Passive Observer active");
    } else {
        ESP_LOGW(TAG, "ble_gap_disc failed (%d)", rc2);
    }
}

static void ble_on_sync(void)
{
    start_ble_discovery();
}

static void ble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_scanner_init(void)
{
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nimble_port_init failed (%s) - continuing without BLE", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = ble_on_sync;
    nimble_port_freertos_init(ble_host_task);
    return ESP_OK;
}

bool ble_scanner_is_active(void)
{
    return s_ble_active;
}

uint32_t ble_scanner_frame_count(void)
{
    return s_ble_frames;
}
