#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_MAX_SATS      16
#define GW_MAX_EMITTERS  24
#define GW_MAX_HIST      64
#define GW_MAX_BREACHES  8
#define GW_MAX_ZONES     8
#define GW_ZONE_ANCHORS  16

typedef enum {
    GW_UART_AUTO = 0,
    GW_UART_EXT_13_15,   /* TX=13, RX=15 (Cardputer-Adv EXT header default) */
    GW_UART_EXT_15_13,   /* TX=15, RX=13 (swapped polarity) */
    GW_UART_GROVE_2_1,   /* TX=2,  RX=1  (Grove Port A) */
    GW_UART_GROVE_1_2,   /* TX=1,  RX=2  (Grove Port A swapped) */
    GW_UART_MODE_COUNT
} gw_uart_preset_t;

typedef struct {
    char constell;       /* 'G'=GPS, 'R'=GLO, 'E'=GAL, 'B'=BDS */
    uint8_t prn;
    int8_t el;
    uint16_t az;
    uint8_t snr;
} gw_sat_t;

typedef struct {
    uint8_t mac[6];
    char mac_str[18];
    char label[20];
    uint8_t proto;       /* 0=WiFi, 1=BLE */
    uint8_t channel;
    int8_t rssi;
    int8_t peak_rssi;
    bool hidden;
    uint8_t cam_score;
    uint8_t pps;
} gw_emitter_t;

typedef struct {
    char uas_id[24];
    int16_t dist_m;
    int16_t agl_m;
    float speed_mps;
    int8_t rssi;
} gw_drone_t;

typedef struct {
    uint32_t uptime_s;
    uint8_t peak;
} gw_breach_t;

typedef struct {
    /* Link mode */
    bool c6_connected;
    uint64_t c6_last_rx_ms;
    gw_uart_preset_t uart_preset;
    gw_uart_preset_t uart_active;

    /* Threat fusion */
    uint8_t level;       /* 0=NOMINAL, 1=ADVISORY, 2=WARNING, 3=CRITICAL */
    uint8_t score;       /* 0..100 */
    uint32_t flags;
    char summary[64];
    uint8_t s_rf, s_kin, s_snr, s_clk, s_con, s_jam;
    uint8_t jacc_pct;
    float disp_m;

    /* GNSS */
    bool has_fix;
    double lat;
    double lon;
    float alt_m;
    float speed_mps;
    uint8_t sats;
    float snr_mean;
    float snr_sd;
    uint8_t sky_cnt;
    gw_sat_t sky_sats[GW_MAX_SATS];

    /* 2.4 GHz RF & 16-ch ED Spectrum (Ch 11..26) */
    uint16_t wifi_cnt;
    uint16_t i154_cnt;
    uint16_t ble_cnt;
    int8_t ed_dbm[16];
    float ed_base[16];
    float ed_delta_db;
    int8_t ed_peak_dbm;

    /* CSI Perimeter Sentry */
    uint8_t csi_mot;
    bool csi_alert;
    uint8_t csi_thresh;
    uint8_t csi_hist[GW_MAX_HIST];
    uint8_t csi_hist_len;
    uint8_t csi_state;    /* 0=CAL, 1=LOWDATA, 2=STILL, 3=MAYBE, 4=MOTION */
    uint8_t csi_cal_pct;  /* 0..100 */
    uint8_t csi_rel;      /* 0..100 */
    bool csi_presence;    /* 15s latched presence */
    uint8_t csi_targets;  /* 0..4 active multi-path TX */
    uint8_t csi_amp;
    uint8_t csi_phase;
    uint8_t csi_corr;
    bool csi_s3_active;   /* true when native ESP32-S3 hardware CSI is running */
    uint8_t csi_s3_ch;
    uint8_t csi_view;     /* 0=GRAPH, 1=SCOPE (4-path radar), 2=VITALS (breathing) */
    uint8_t csi_path_sc[4];
    int8_t  csi_path_rssi[4];
    uint16_t csi_path_id[4];
    uint8_t csi_vit_bpm;
    uint8_t csi_vit_conf;
    uint8_t csi_vit_wave[48];
    uint8_t csi_vit_wave_len;
    uint8_t sentry_state; /* 0=disarmed, 1..5=arming, 10=armed, 11=BREACH */
    uint16_t breach_cnt;
    uint8_t breach_log_cnt;
    gw_breach_t breach_log[GW_MAX_BREACHES];

    /* RF Fingerprint Zones */
    char zone_name[16];
    uint8_t zone_pct;
    bool zone_conflict;
    uint8_t zone_saved_cnt;

    /* Emitters, Cameras, Foxhunt, Drones, Shadow */
    uint8_t emitter_cnt;
    gw_emitter_t emitters[GW_MAX_EMITTERS];
    uint8_t cam_suspects;
    uint8_t top_cam_score;
    bool fox_active;
    char fox_mac[18];
    char fox_label[20];
    int8_t fox_rssi;
    int8_t fox_peak;
    uint16_t fox_pps;

    uint8_t drone_cnt;
    gw_drone_t drone_top;
    uint8_t shadow_cnt;

    /* Controls & OPSEC */
    char sim_mode[12];
    bool ap_on;
    char led_mode[10];
    bool geiger_audio;
    bool privacy_mode;    /* Masks MACs (AA:BB:CC:XX:XX:XX) & clips SSIDs for filming */
    bool watch_hit;       /* True when a watchlisted MAC is currently in range */
    char watch_hit_label[20];
    uint32_t uptime_s;
} gw_state_t;

#ifdef __cplusplus
}
#endif
