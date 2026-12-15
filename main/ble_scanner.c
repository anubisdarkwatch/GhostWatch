#include "ble_scanner.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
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

static bool has_prefix_ci(const char *s, const char *pfx)
{
    size_t n = strlen(pfx);
    return strncasecmp(s, pfx, n) == 0;
}

static void parse_adv_payload(const uint8_t addr[6], uint8_t addr_type,
                              const uint8_t *data, uint8_t len, int8_t rssi)
{
    uint64_t now = now_ms_u64();
    s_ble_frames++;

    shadow_kind_t  kind = SHADOW_KIND_BLE_GENERIC;
    shadow_owner_t owner = SHADOW_OWNER_UNKNOWN;
    shadow_conf_t  conf = SHADOW_CONF_LOW;
    char detail[16] = "";
    char adv_name[24] = "";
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

        /* 1. Complete / Shortened Local Name (0x08 / 0x09) */
        if ((ad_type == 0x08 || ad_type == 0x09) && val_len > 0) {
            size_t cn = (val_len < sizeof(adv_name) - 1) ? val_len : (sizeof(adv_name) - 1);
            memcpy(adv_name, ad_val, cn);
            adv_name[cn] = '\0';
        }
        /* 2. Complete / Incomplete list of 16-bit Service UUIDs (0x02 / 0x03) */
        else if ((ad_type == 0x02 || ad_type == 0x03) && val_len >= 2) {
            for (size_t k = 0; k + 1 < val_len; k += 2) {
                uint16_t u16 = (uint16_t)ad_val[k] | ((uint16_t)ad_val[k + 1] << 8);
                if (u16 == 0xFD5F) {
                    kind = SHADOW_KIND_BLE_META;
                    conf = SHADOW_CONF_HIGH;
                    snprintf(detail, sizeof(detail), "Meta-Glasses");
                } else if (u16 >= 0x3100 && u16 <= 0x3500) {
                    kind = SHADOW_KIND_BLE_RAVEN;
                    conf = SHADOW_CONF_HIGH;
                    snprintf(detail, sizeof(detail), "Raven-%04X", u16);
                } else if (u16 >= 0x3081 && u16 <= 0x3083) {
                    kind = SHADOW_KIND_BLE_HACKER;
                    conf = SHADOW_CONF_HIGH;
                    snprintf(detail, sizeof(detail), "FlipperZero");
                } else if (u16 == 0x1101) {
                    if (kind == SHADOW_KIND_BLE_GENERIC) {
                        kind = SHADOW_KIND_BLE_SKIMMER;
                        conf = SHADOW_CONF_MED;
                        snprintf(detail, sizeof(detail), "SPP-Skimmer");
                    }
                } else if (u16 == 0xFE07) {
                    if (kind == SHADOW_KIND_BLE_GENERIC) {
                        kind = SHADOW_KIND_BLE_LISTENER;
                        conf = SHADOW_CONF_MED;
                        snprintf(detail, sizeof(detail), "Sonos-Mic");
                    }
                } else if (u16 == 0xFEED || u16 == 0xFEEC) {
                    if (kind == SHADOW_KIND_BLE_GENERIC) {
                        kind = SHADOW_KIND_BLE_TILE;
                        conf = SHADOW_CONF_HIGH;
                    }
                }
            }
        }
        /* 3. Service Data - 16-bit UUID (0x16) */
        else if (ad_type == 0x16 && val_len >= 4) {
            uint16_t uuid16 = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (uuid16 == 0xFFFA && ad_val[2] == 0x0D && val_len >= 29) {
                /* ASTM F3411 Drone Remote ID: [0xFA, 0xFF][0x0D][msg_counter][25B+ ODID] */
                drone_rid_feed_odid(addr, &ad_val[4], (size_t)(val_len - 4), rssi, 1, now);
            } else if (uuid16 == 0xFEED || uuid16 == 0xFEEC) {
                kind = SHADOW_KIND_BLE_TILE;
                conf = SHADOW_CONF_HIGH;
                fp_hash = fnv1a_32(ad_val, val_len > 10 ? 10 : val_len);
                /* Tile public/separated state heuristic */
                owner = (val_len >= 5 && (ad_val[2] & 0x01)) ? SHADOW_OWNER_AWAY : SHADOW_OWNER_WITH;
            } else if (uuid16 == 0xFD5A) {
                /* Samsung SmartTag: state bits in byte 2 high nibble */
                kind = SHADOW_KIND_BLE_SMARTTAG;
                conf = SHADOW_CONF_HIGH;
                fp_hash = fnv1a_32(ad_val, val_len > 12 ? 12 : val_len);
                uint8_t st = (ad_val[2] >> 5) & 0x07;
                if (st == 0x01) owner = SHADOW_OWNER_WITH;
                else if (st == 0x02 || st == 0x03 || st == 0x05) owner = SHADOW_OWNER_AWAY;
                else if (st == 0x00) owner = SHADOW_OWNER_UNPAIRED;
            } else if (uuid16 == 0xFEAA) {
                /* Google Find My Device Network (FMDN): 0x40=nearby, 0x41=separated/unwanted */
                kind = SHADOW_KIND_BLE_FMDN;
                conf = SHADOW_CONF_HIGH;
                fp_hash = fnv1a_32(ad_val, val_len > 12 ? 12 : val_len);
                if (ad_val[2] == 0x41) owner = SHADOW_OWNER_AWAY;
                else if (ad_val[2] == 0x40) owner = SHADOW_OWNER_WITH;
            } else if (uuid16 == 0xFD5F) {
                kind = SHADOW_KIND_BLE_META;
                conf = SHADOW_CONF_HIGH;
                snprintf(detail, sizeof(detail), "Meta-Glasses");
            } else if (uuid16 == 0xFE07) {
                kind = SHADOW_KIND_BLE_LISTENER;
                conf = SHADOW_CONF_MED;
                snprintf(detail, sizeof(detail), "Sonos-Mic");
            }
        }
        /* 4. Manufacturer Specific Data (0xFF) */
        else if (ad_type == 0xFF && val_len >= 4) {
            uint16_t mfg = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (mfg == 0x004C) {
                /* Apple Continuity / Find My / AirTag */
                uint8_t ctype = ad_val[2];
                uint8_t clen  = ad_val[3];
                if (ctype == 0x12) {
                    kind = SHADOW_KIND_BLE_AIRTAG;
                    conf = SHADOW_CONF_HIGH;
                    fp_hash = fnv1a_32(&ad_val[2], val_len - 2 > 10 ? 10 : (size_t)(val_len - 2));
                    /* Find My payload len: 0x02 = nearby owner, >=0x19 (25B offline key) = AWAY! */
                    if (clen >= 0x19) owner = SHADOW_OWNER_AWAY;
                    else if (clen == 0x02) owner = SHADOW_OWNER_WITH;
                } else if (ctype == 0x07 && clen >= 0x19 && val_len >= 6 && ad_val[4] == 0x05) {
                    /* Unpaired AirTag setup broadcast */
                    kind = SHADOW_KIND_BLE_AIRTAG;
                    conf = SHADOW_CONF_HIGH;
                    owner = SHADOW_OWNER_UNPAIRED;
                    snprintf(detail, sizeof(detail), "AirTag-New");
                }
            } else if (mfg == 0x09C8) {
                /* Flock Safety registered Bluetooth SIG Company ID */
                kind = SHADOW_KIND_BLE_FLOCK;
                conf = SHADOW_CONF_HIGH;
                snprintf(detail, sizeof(detail), "Flock-09C8");
            } else if (mfg == 0x0FB2) {
                /* PLAUD AI covert voice recorder registered Company ID */
                kind = SHADOW_KIND_BLE_RECORDER;
                conf = SHADOW_CONF_HIGH;
                snprintf(detail, sizeof(detail), "PLAUD-Rec");
            } else if (mfg == 0x01AB || mfg == 0x058E || mfg == 0x0D53 || mfg == 0x03C2) {
                /* Meta / Luxottica / Snap recording eyewear Company IDs */
                kind = SHADOW_KIND_BLE_META;
                conf = SHADOW_CONF_HIGH;
                snprintf(detail, sizeof(detail), (mfg == 0x03C2) ? "Snap-Specs" : "RayBan-Meta");
            } else if (mfg == 0x05A7) {
                /* Sonos smart speaker */
                if (kind == SHADOW_KIND_BLE_GENERIC) {
                    kind = SHADOW_KIND_BLE_LISTENER;
                    conf = SHADOW_CONF_MED;
                    snprintf(detail, sizeof(detail), "Sonos-Mic");
                }
            }
        }

        pos += 1 + ad_len;
    }

    /* 5. Secondary advertised-name classification (Flock / Skimmers / Recorders / Flipper) */
    if (adv_name[0]) {
        if (strcasestr(adv_name, "flock") || strcasestr(adv_name, "penguin") || strcasestr(adv_name, "pigvision")) {
            kind = SHADOW_KIND_BLE_FLOCK;
            conf = SHADOW_CONF_HIGH;
            snprintf(detail, sizeof(detail), "%.15s", adv_name);
        } else if (strcasestr(adv_name, "plaud")) {
            kind = SHADOW_KIND_BLE_RECORDER;
            conf = SHADOW_CONF_HIGH;
            snprintf(detail, sizeof(detail), "%.15s", adv_name);
        } else if (has_prefix_ci(adv_name, "HC-05") || has_prefix_ci(adv_name, "HC-06") ||
                   has_prefix_ci(adv_name, "HC-03") || has_prefix_ci(adv_name, "RN42") ||
                   has_prefix_ci(adv_name, "BT04-A")) {
            kind = SHADOW_KIND_BLE_SKIMMER;
            conf = SHADOW_CONF_HIGH;
            snprintf(detail, sizeof(detail), "%.15s", adv_name);
        } else if (strcasestr(adv_name, "flipper")) {
            kind = SHADOW_KIND_BLE_HACKER;
            conf = SHADOW_CONF_HIGH;
            snprintf(detail, sizeof(detail), "%.15s", adv_name);
        } else if (strcasestr(adv_name, "ray-ban") || strcasestr(adv_name, "spectacles")) {
            kind = SHADOW_KIND_BLE_META;
            conf = SHADOW_CONF_HIGH;
            snprintf(detail, sizeof(detail), "%.15s", adv_name);
        }
    }

    /* Feed active Foxhunt Geiger counter for BLE trackers/emitters too */
    cam_foxhunt_observe_ble(addr, rssi, now);

    /* Static public BLE devices (or strong non-tracker beacons) enrich the RF Anchor Table */
    if (is_public_static && kind == SHADOW_KIND_BLE_GENERIC && rssi >= -85) {
        rf_scanner_ingest_ble_anchor(addr_to_u64(addr), rssi, now);
    }

    /* Feed trackers, TSCM detections, and strong BLE emitters to Shadow/TSCM detector */
    if (kind != SHADOW_KIND_BLE_GENERIC || rssi >= -78) {
        uint64_t fp_id = (fp_hash != 0)
            ? (((uint64_t)kind << 48) | (uint64_t)fp_hash)
            : addr_to_u64(addr);
        shadow_detector_observe_ex(fp_id, kind, addr, rssi, owner, conf,
                                   detail[0] ? detail : NULL, now);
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
        ESP_LOGI(TAG, "BLE 5.0 Extended Passive Observer active (1M + Coded PHY + TSCM)");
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
        ESP_LOGI(TAG, "BLE Passive Observer active (TSCM + Tracker Owner-State)");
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
