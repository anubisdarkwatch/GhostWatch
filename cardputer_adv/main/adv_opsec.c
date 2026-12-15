#include "adv_opsec.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "adv_opsec";

typedef struct {
    uint8_t pin_enabled;
    uint8_t duress_enabled;
    char    pin[5];
    char    duress_pin[5];
} opsec_sec_db_t;

typedef struct {
    uint8_t  watch_cnt;
    uint8_t  ignore_cnt;
    uint64_t watch[OPSEC_MAX_WATCH];
    uint64_t ignore[OPSEC_MAX_IGNORE];
} opsec_lists_db_t;

static opsec_sec_db_t   s_sec;
static opsec_lists_db_t s_lists;
static uint8_t          s_wrong = 0;

static uint64_t mac6_to_u64(const uint8_t m[6])
{
    return ((uint64_t)m[0] << 40) | ((uint64_t)m[1] << 32) | ((uint64_t)m[2] << 24) |
           ((uint64_t)m[3] << 16) | ((uint64_t)m[4] << 8)  | (uint64_t)m[5];
}

static void save_sec(void)
{
    nvs_handle_t h;
    if (nvs_open("gw_sec", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "sec", &s_sec, sizeof(s_sec));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_lists(void)
{
    nvs_handle_t h;
    if (nvs_open("gw_lists", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "lists", &s_lists, sizeof(s_lists));
        nvs_commit(h);
        nvs_close(h);
    }
}

void adv_opsec_init(void)
{
    memset(&s_sec, 0, sizeof(s_sec));
    memset(&s_lists, 0, sizeof(s_lists));
    s_wrong = 0;

    nvs_handle_t h;
    if (nvs_open("gw_sec", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_sec);
        if (nvs_get_blob(h, "sec", &s_sec, &sz) != ESP_OK) {
            memset(&s_sec, 0, sizeof(s_sec));
        }
        nvs_close(h);
    }
    if (nvs_open("gw_lists", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_lists);
        if (nvs_get_blob(h, "lists", &s_lists, &sz) != ESP_OK ||
            s_lists.watch_cnt > OPSEC_MAX_WATCH || s_lists.ignore_cnt > OPSEC_MAX_IGNORE) {
            memset(&s_lists, 0, sizeof(s_lists));
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "OPSEC loaded (PIN=%s Duress=%s Watch=%u Ignore=%u)",
             s_sec.pin_enabled ? "ON" : "OFF",
             s_sec.duress_enabled ? "ON" : "OFF",
             s_lists.watch_cnt, s_lists.ignore_cnt);
}

bool adv_opsec_pin_enabled(void) { return s_sec.pin_enabled != 0; }
bool adv_opsec_duress_enabled(void) { return s_sec.duress_enabled != 0; }
uint8_t adv_opsec_wrong_count(void) { return s_wrong; }

void adv_opsec_set_pin(const char pin4[5])
{
    if (!pin4 || strlen(pin4) != 4) return;
    memcpy(s_sec.pin, pin4, 5);
    s_sec.pin_enabled = 1;
    s_wrong = 0;
    save_sec();
}

void adv_opsec_set_duress(const char pin4[5])
{
    if (!pin4 || strlen(pin4) != 4) return;
    memcpy(s_sec.duress_pin, pin4, 5);
    s_sec.duress_enabled = 1;
    save_sec();
}

void adv_opsec_clear_pins(void)
{
    memset(&s_sec, 0, sizeof(s_sec));
    s_wrong = 0;
    save_sec();
}

void adv_opsec_duress_wipe(void)
{
    /* Silently erase saved RF Zones and Watch/Ignore lists from NVS */
    memset(&s_lists, 0, sizeof(s_lists));
    nvs_handle_t h;
    if (nvs_open("gw_zones", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("gw_lists", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    s_wrong = 0;
}

opsec_pin_result_t adv_opsec_check_pin(const char entered[5])
{
    if (!s_sec.pin_enabled) return OPSEC_PIN_OK;
    if (s_sec.duress_enabled && strcmp(entered, s_sec.duress_pin) == 0) {
        adv_opsec_duress_wipe();
        return OPSEC_PIN_DURESS;
    }
    if (strcmp(entered, s_sec.pin) == 0) {
        s_wrong = 0;
        return OPSEC_PIN_OK;
    }
    s_wrong++;
    if (s_wrong >= 10) {
        adv_opsec_duress_wipe();
        return OPSEC_PIN_AUTOWIPE;
    }
    return OPSEC_PIN_WRONG;
}

bool adv_opsec_toggle_watch(const uint8_t mac[6])
{
    uint64_t id = mac6_to_u64(mac);
    for (uint8_t i = 0; i < s_lists.watch_cnt; i++) {
        if (s_lists.watch[i] == id) {
            memmove(&s_lists.watch[i], &s_lists.watch[i + 1],
                    sizeof(uint64_t) * (s_lists.watch_cnt - i - 1));
            s_lists.watch_cnt--;
            save_lists();
            return false;
        }
    }
    if (s_lists.watch_cnt >= OPSEC_MAX_WATCH) {
        memmove(&s_lists.watch[0], &s_lists.watch[1], sizeof(uint64_t) * (OPSEC_MAX_WATCH - 1));
        s_lists.watch[OPSEC_MAX_WATCH - 1] = id;
    } else {
        s_lists.watch[s_lists.watch_cnt++] = id;
    }
    save_lists();
    return true;
}

bool adv_opsec_is_watched(const uint8_t mac[6])
{
    uint64_t id = mac6_to_u64(mac);
    for (uint8_t i = 0; i < s_lists.watch_cnt; i++) {
        if (s_lists.watch[i] == id) return true;
    }
    return false;
}

uint8_t adv_opsec_watch_count(void) { return s_lists.watch_cnt; }

bool adv_opsec_toggle_ignore(const uint8_t mac[6])
{
    uint64_t id = mac6_to_u64(mac);
    for (uint8_t i = 0; i < s_lists.ignore_cnt; i++) {
        if (s_lists.ignore[i] == id) {
            memmove(&s_lists.ignore[i], &s_lists.ignore[i + 1],
                    sizeof(uint64_t) * (s_lists.ignore_cnt - i - 1));
            s_lists.ignore_cnt--;
            save_lists();
            return false;
        }
    }
    if (s_lists.ignore_cnt >= OPSEC_MAX_IGNORE) {
        memmove(&s_lists.ignore[0], &s_lists.ignore[1], sizeof(uint64_t) * (OPSEC_MAX_IGNORE - 1));
        s_lists.ignore[OPSEC_MAX_IGNORE - 1] = id;
    } else {
        s_lists.ignore[s_lists.ignore_cnt++] = id;
    }
    save_lists();
    return true;
}

bool adv_opsec_is_ignored(const uint8_t mac[6])
{
    uint64_t id = mac6_to_u64(mac);
    for (uint8_t i = 0; i < s_lists.ignore_cnt; i++) {
        if (s_lists.ignore[i] == id) return true;
    }
    return false;
}

uint8_t adv_opsec_ignore_count(void) { return s_lists.ignore_cnt; }

void adv_opsec_mask_mac(const char *mac_str, char *out, size_t out_sz, bool privacy)
{
    if (!out || out_sz == 0) return;
    if (!mac_str || !mac_str[0]) { out[0] = '\0'; return; }
    if (!privacy || strlen(mac_str) < 8) {
        snprintf(out, out_sz, "%s", mac_str);
        return;
    }
    snprintf(out, out_sz, "%.8s:XX:XX:XX", mac_str);
}

void adv_opsec_mask_name(const char *name, char *out, size_t out_sz, bool privacy)
{
    if (!out || out_sz == 0) return;
    if (!name || !name[0]) { out[0] = '\0'; return; }
    if (!privacy || name[0] == '<') {
        snprintf(out, out_sz, "%s", name);
        return;
    }
    size_t len = strlen(name);
    if (len <= 3) {
        snprintf(out, out_sz, "%s***", name);
    } else {
        snprintf(out, out_sz, "%.3s***", name);
    }
}
