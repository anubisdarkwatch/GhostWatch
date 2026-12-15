#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VAULT_MAX_HITS    16
#define VAULT_MAX_PROBES  12
#define VAULT_MAX_BASE    32

typedef enum {
    VAULT_TOOL_MENU = 0,
    VAULT_TOOL_IDS,       /* 1. Wi-Fi Attack IDS (Deauth / Evil-Twin / Beacon Flood) */
    VAULT_TOOL_TSCM,      /* 2. TSCM Watchlist (ALPR / Bodycam / Cams / Pineapple / Burst TX) */
    VAULT_TOOL_SWEEP,     /* 3. Room Bug Sweep Baseline Delta (NEW / HOT emitters) */
    VAULT_TOOL_CHAN,      /* 4. 13-Ch Promiscuous Frame & Activity Monitor */
    VAULT_TOOL_PROBES,    /* 5. Passive Probe-Request & Stalker Tracker */
    VAULT_TOOL_BLACKOUT,  /* 6. OPSEC Blackout Stealth Watch */
    VAULT_TOOL_COUNT
} vault_tool_t;

typedef struct {
    char tag[10];         /* "ALPR", "BODYCAM", "META", "REC", "SKIM", "CAM", "HACK", "MIC", "BURST", "NEW", "HOT" */
    char label[20];
    char mac_str[18];
    uint8_t ch;
    int8_t rssi;
    uint16_t pps;
    uint8_t conf;         /* 1=LOW, 2=MED, 3=HIGH per-signature confidence */
} vault_hit_t;

typedef struct {
    char ssid[20];
    char mac_tail[9];     /* XX:XX:XX */
    int8_t rssi;
    uint8_t ch;
    uint16_t count;
} vault_probe_t;

typedef struct {
    bool active;
    bool blackout;
    uint8_t cur_ch;

    /* Wi-Fi Attack IDS */
    uint32_t deauth_total;
    uint16_t deauth_5s;
    uint16_t bcn_pps;
    uint16_t prb_pps;
    uint16_t dat_pps;
    uint16_t dea_pps;
    bool deauth_alert;
    bool evil_twin_alert;
    bool flood_alert;
    char attacker_mac[18];
    uint8_t attacker_ch;
    char evil_ssid[20];

    /* Per-channel activity (Ch 1..13 -> index 0..12) */
    uint16_t ch_pkts[13];

    /* TSCM Watchlist hits */
    uint8_t tscm_cnt;
    vault_hit_t tscm_hits[VAULT_MAX_HITS];

    /* Room Bug Sweep */
    bool room_locked;
    uint8_t room_base_cnt;
    uint8_t sweep_cnt;
    vault_hit_t sweep_hits[VAULT_MAX_HITS];

    /* Passive Probe Requests */
    uint8_t probe_cnt;
    vault_probe_t probes[VAULT_MAX_PROBES];
} vault_state_t;

/** Enable or disable the passive promiscuous TSCM Vault sniffer. */
void adv_vault_set_active(bool on);
bool adv_vault_is_active(void);

/** 1 Hz update tick (channel hop, PPS calc, IDS alert evaluation). Returns true on new IDS alert. */
bool adv_vault_step_1hz(const gw_state_t *gw);

/** Fast 250ms channel hopper while Vault is active. */
void adv_vault_hop_tick(void);

/** Snapshot current Vault telemetry safely. */
void adv_vault_get_snapshot(vault_state_t *out);

/** Vault actions */
void adv_vault_lock_room(const gw_state_t *gw);
void adv_vault_clear_ids(void);

#ifdef __cplusplus
}
#endif
