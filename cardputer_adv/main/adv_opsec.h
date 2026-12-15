#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPSEC_MAX_WATCH   8
#define OPSEC_MAX_IGNORE  16

typedef enum {
    OPSEC_PIN_OK = 0,
    OPSEC_PIN_DURESS,
    OPSEC_PIN_WRONG,
    OPSEC_PIN_AUTOWIPE,
} opsec_pin_result_t;

/** Load PIN/Duress config and Watch/Ignore MAC lists from NVS. */
void adv_opsec_init(void);

/** PIN Lock & Duress PIN */
bool adv_opsec_pin_enabled(void);
bool adv_opsec_duress_enabled(void);
uint8_t adv_opsec_wrong_count(void);
void adv_opsec_set_pin(const char pin4[5]);
void adv_opsec_set_duress(const char pin4[5]);
void adv_opsec_clear_pins(void);
opsec_pin_result_t adv_opsec_check_pin(const char entered[5]);

/** Silent Duress / Auto-Wipe: erases saved RF Zones, Watch/Ignore lists, & security flags. */
void adv_opsec_duress_wipe(void);

/** Watchlist & Ignore List (persisted in NVS) */
bool adv_opsec_toggle_watch(const uint8_t mac[6]);
bool adv_opsec_is_watched(const uint8_t mac[6]);
uint8_t adv_opsec_watch_count(void);

bool adv_opsec_toggle_ignore(const uint8_t mac[6]);
bool adv_opsec_is_ignored(const uint8_t mac[6]);
uint8_t adv_opsec_ignore_count(void);

/** Privacy / Filming Mode masking helpers (screen-only, never alters stored data) */
void adv_opsec_mask_mac(const char *mac_str, char *out, size_t out_sz, bool privacy);
void adv_opsec_mask_name(const char *name, char *out, size_t out_sz, bool privacy);

#ifdef __cplusplus
}
#endif
