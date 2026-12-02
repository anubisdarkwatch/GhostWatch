#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAM_MAX_TRACKS 20

typedef struct {
    bool     used;
    uint8_t  mac[6];
    char     vendor[12];
    uint8_t  channel;
    int8_t   rssi_dbm;
    int8_t   peak_rssi_dbm;
    bool     hidden_ssid;
    bool     cam_oui;
    uint16_t cur_sec_pkts;
    uint32_t cur_sec_bytes;
    uint16_t last_pps;          /* Data frames/sec in previous 1s window */
    uint16_t last_kbps;         /* Approx KB/s in previous 1s window */
    uint8_t  steady_secs;       /* Consecutive seconds of continuous video-like streaming */
    uint8_t  cam_score;         /* 0..100 likelihood of covert streaming camera */
    uint64_t last_seen_ms;
} cam_candidate_t;

typedef struct {
    bool     active;
    uint8_t  target_mac[6];
    char     label[16];         /* e.g. "CAM:Tuya", "TRK:AirTag", "MAC" */
    int8_t   rssi_dbm;
    int8_t   peak_rssi_dbm;
    uint16_t pps;
    uint32_t age_ms;
    uint8_t  target_idx;        /* Currently selected index in candidate list */
} foxhunt_state_t;

typedef struct {
    cam_candidate_t cams[CAM_MAX_TRACKS];
    uint8_t         count;
    uint8_t         suspect_count;  /* cam_score >= 50 */
    uint8_t         top_cam_score;
    foxhunt_state_t fox;
} cam_foxhunt_snapshot_t;

void cam_foxhunt_init(void);

/** Called from Wi-Fi promiscuous callback on DATA/MGMT frames (non-blocking lock). */
void cam_foxhunt_observe_wifi(const uint8_t mac[6], int8_t rssi_dbm, uint8_t channel,
                              uint16_t pkt_len, bool is_data, bool is_hidden_beacon,
                              uint64_t now_ms);

/** Called from BLE scanner callback so Foxhunt can also track BLE trackers/tags! */
void cam_foxhunt_observe_ble(const uint8_t mac[6], int8_t rssi_dbm, uint64_t now_ms);

/** 1 Hz scoring tick: computes streaming cadence, kbps, camera suspicion & foxhunt pps. */
void cam_foxhunt_tick_1hz(uint64_t now_ms);

/** Copy sorted snapshot (highest camera suspicion first) + current Foxhunt Geiger state. */
void cam_foxhunt_get_snapshot(cam_foxhunt_snapshot_t *out, uint64_t now_ms);

/** Fast lightweight Foxhunt-only read (safe for 2 Hz Geiger updates). */
void cam_foxhunt_get_fox(foxhunt_state_t *out, uint64_t now_ms);

/** Lock Foxhunt onto a specific MAC + label. */
void cam_foxhunt_set_target(const uint8_t mac[6], const char *label);

/** Cycle Foxhunt through top camera suspects / active transmitters (or disable if none). */
void cam_foxhunt_cycle_target(void);

/** Stop Foxhunt mode. */
void cam_foxhunt_stop(void);

#ifdef __cplusplus
}
#endif
