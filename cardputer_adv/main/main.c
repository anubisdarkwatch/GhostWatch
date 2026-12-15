#include <stdio.h>
#include <string.h>
#include "adv_audio.h"
#include "adv_c6_link.h"
#include "adv_csi.h"
#include "adv_display.h"
#include "adv_keyboard.h"
#include "adv_opsec.h"
#include "adv_standalone.h"
#include "adv_ui.h"
#include "adv_vault.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gw_state.h"
#include "nvs_flash.h"

static const char *TAG = "gw_adv";

static gw_state_t s_state;
static SemaphoreHandle_t s_mtx = NULL;

static int s_page = 0;
static int s_fox_cursor = 0;
static int s_ctrl_cursor = 0;
static char s_toast[48] = "";
static int64_t s_toast_until_ms = 0;

static void set_toast(const char *msg, int dur_ms);

/* Hidden TSCM Vault state & classic Konami Code ring buffer (U U D D L R L R B A) */
static bool s_in_vault = false;
static bool s_blackout = false;
static vault_tool_t s_vault_tool = VAULT_TOOL_MENU;
static int s_vault_cursor = 0;
static adv_action_t s_konami_buf[10];
static int s_konami_len = 0;
static const adv_action_t s_konami_seq[10] = {
    ADV_ACT_UP, ADV_ACT_UP, ADV_ACT_DOWN, ADV_ACT_DOWN,
    ADV_ACT_PREV, ADV_ACT_NEXT, ADV_ACT_PREV, ADV_ACT_NEXT,
    ADV_ACT_KEY_B, ADV_ACT_KEY_A
};

static bool check_konami(adv_action_t act)
{
    if (act == ADV_ACT_NONE) return false;
    if (s_konami_len < 10) {
        s_konami_buf[s_konami_len++] = act;
    } else {
        memmove(s_konami_buf, s_konami_buf + 1, sizeof(adv_action_t) * 9);
        s_konami_buf[9] = act;
    }
    if (s_konami_len == 10 && memcmp(s_konami_buf, s_konami_seq, sizeof(s_konami_seq)) == 0) {
        s_konami_len = 0;
        return true;
    }
    return false;
}

static void enter_vault(void)
{
    s_in_vault = true;
    s_vault_tool = VAULT_TOOL_MENU;
    s_vault_cursor = 0;
    adv_audio_vault_chime(s_state.geiger_audio);
    for (int f = 0; f < 60; f++) {
        adv_ui_vault_unlock(f);
        if (f >= 18) {
            adv_action_t skip = adv_keyboard_poll();
            if (skip == ADV_ACT_ENTER || skip == ADV_ACT_ESC) break;
        }
        vTaskDelay(pdMS_TO_TICKS(34));
    }
    adv_csi_set_active(false, 0);
    adv_vault_set_active(true);
    set_toast("TSCM Vault unlocked (passive IDS)", 2600);
}

static void exit_vault(void)
{
    s_in_vault = false;
    s_blackout = false;
    s_vault_tool = VAULT_TOOL_MENU;
    adv_display_set_backlight(true);
    adv_vault_set_active(false);
    set_toast("Returned to GhostWatch HUD", 1800);
}

static void handle_vault_action(adv_action_t act)
{
    if (s_blackout) {
        s_blackout = false;
        adv_display_set_backlight(true);
        s_vault_tool = VAULT_TOOL_MENU;
        set_toast("OPSEC Blackout ended", 2000);
        return;
    }

    if (act >= ADV_ACT_TAB_0 && act <= ADV_ACT_TAB_6) {
        exit_vault();
        s_page = (int)(act - ADV_ACT_TAB_0);
        return;
    }
    if (act == ADV_ACT_ESC) {
        if (s_vault_tool != VAULT_TOOL_MENU) {
            s_vault_tool = VAULT_TOOL_MENU;
            s_vault_cursor = 0;
        } else {
            exit_vault();
        }
        return;
    }

    if (s_vault_tool == VAULT_TOOL_MENU) {
        if (act == ADV_ACT_UP)        s_vault_cursor = (s_vault_cursor + 5) % 6;
        else if (act == ADV_ACT_DOWN) s_vault_cursor = (s_vault_cursor + 1) % 6;
        else if (act == ADV_ACT_ENTER) {
            vault_tool_t chosen = (vault_tool_t)(s_vault_cursor + 1);
            if (chosen == VAULT_TOOL_BLACKOUT) {
                s_blackout = true;
                adv_display_set_backlight(false);
                if (s_state.c6_connected) adv_c6_link_send_cmd("CMD:LED:stealth");
            } else {
                s_vault_tool = chosen;
                s_vault_cursor = 0;
            }
        }
        return;
    }

    if (act == ADV_ACT_CLEAR) {
        adv_vault_clear_ids();
        set_toast("Vault IDS / probes cleared", 2000);
    } else if (act == ADV_ACT_RECAL && s_vault_tool == VAULT_TOOL_SWEEP) {
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            adv_vault_lock_room(&s_state);
            xSemaphoreGive(s_mtx);
        }
        set_toast("Room RF baseline LOCKED", 2200);
    } else if (s_vault_tool == VAULT_TOOL_TSCM || s_vault_tool == VAULT_TOOL_SWEEP) {
        vault_state_t vs;
        adv_vault_get_snapshot(&vs);
        int n = (s_vault_tool == VAULT_TOOL_SWEEP) ? vs.sweep_cnt : vs.tscm_cnt;
        const vault_hit_t *hits = (s_vault_tool == VAULT_TOOL_SWEEP) ? vs.sweep_hits : vs.tscm_hits;
        if (act == ADV_ACT_UP && n > 0)        s_vault_cursor = (s_vault_cursor + n - 1) % n;
        else if (act == ADV_ACT_DOWN && n > 0) s_vault_cursor = (s_vault_cursor + 1) % n;
        else if (act == ADV_ACT_ENTER && n > 0) {
            if (s_vault_cursor >= n) s_vault_cursor = 0;
            const vault_hit_t *h = &hits[s_vault_cursor];
            if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                s_state.fox_active = true;
                snprintf(s_state.fox_mac, sizeof(s_state.fox_mac), "%s", h->mac_str);
                snprintf(s_state.fox_label, sizeof(s_state.fox_label), "%s", h->label);
                s_state.fox_rssi = h->rssi;
                s_state.fox_peak = h->rssi;
                if (s_state.c6_connected) {
                    char cmd[40];
                    snprintf(cmd, sizeof(cmd), "CMD:FOX:MAC:%s", h->mac_str);
                    adv_c6_link_send_cmd(cmd);
                }
                xSemaphoreGive(s_mtx);
            }
            exit_vault();
            s_page = 4; /* Jump straight into Geiger Foxhunt */
            char msg[40];
            snprintf(msg, sizeof(msg), "Foxhunt locked: %.14s", h->label);
            set_toast(msg, 2400);
        }
    }
}

static void set_toast(const char *msg, int dur_ms)
{
    snprintf(s_toast, sizeof(s_toast), "%s", msg ? msg : "");
    s_toast_until_ms = (esp_timer_get_time() / 1000) + dur_ms;
}

static void handle_sim_cycle(gw_state_t *st)
{
    adv_standalone_cycle_sim(st);
    if (st->c6_connected) {
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "CMD:SIM:%s", st->sim_mode);
        adv_c6_link_send_cmd(cmd);
    }
    char msg[36];
    snprintf(msg, sizeof(msg), "Sim mode: %s", st->sim_mode);
    set_toast(msg, 2200);
}

static void handle_zone_save(gw_state_t *st)
{
    if (st->c6_connected) {
        adv_c6_link_send_cmd("CMD:ZONE:SAVE");
        set_toast("Saved RF Zone on C6 Board", 2200);
        return;
    }
    char nm[16];
    if (adv_standalone_save_zone(st, nm, sizeof(nm))) {
        char msg[40];
        snprintf(msg, sizeof(msg), "Saved RF Zone %s (%u/8)", nm, st->zone_saved_cnt);
        set_toast(msg, 2500);
    } else {
        set_toast("Need >=2 Wi-Fi APs to save zone", 2500);
    }
}

static void handle_sentry_toggle(gw_state_t *st)
{
    if (st->c6_connected) {
        adv_c6_link_send_cmd("CMD:SENTRY:TOGGLE");
        set_toast("Toggled C6 CSI Sentry", 2200);
    } else {
        adv_standalone_toggle_sentry();
        set_toast("Toggled Standalone Sentry", 2200);
    }
}

static void handle_uart_cycle(gw_state_t *st)
{
    gw_uart_preset_t nxt = (gw_uart_preset_t)((st->uart_preset + 1) % GW_UART_MODE_COUNT);
    st->uart_preset = nxt;
    adv_c6_link_set_preset(nxt);
    char msg[36];
    snprintf(msg, sizeof(msg), "C6 UART: %s", adv_c6_uart_name(nxt));
    set_toast(msg, 2200);
}

static void run_pin_modal(bool lock_boot, bool duress_setup, gw_state_t *st)
{
    char pin[5] = {0};
    int len = 0;
    char err[36] = "";
    const char *title = lock_boot ? "GHOSTWATCH LOCKED"
                      : (duress_setup ? "SET DURESS PIN" : "SET SECURITY PIN");
    const char *sub   = lock_boot ? "Enter 4-digit PIN:"
                      : (duress_setup ? "Silent wipe PIN (4 digits):" : "Boot unlock PIN (4 digits):");

    while (1) {
        adv_ui_pin_screen(title, sub, len, err, duress_setup);
        char ch = adv_keyboard_poll_char();
        if (ch >= '0' && ch <= '9') {
            err[0] = '\0';
            if (len < 4) {
                pin[len++] = ch;
                pin[len] = '\0';
            }
            if (len == 4) {
                if (lock_boot) {
                    opsec_pin_result_t r = adv_opsec_check_pin(pin);
                    if (r == OPSEC_PIN_OK) {
                        return;
                    } else if (r == OPSEC_PIN_DURESS || r == OPSEC_PIN_AUTOWIPE) {
                        /* Silent wipe: reload empty zones & clear volatile logs seamlessly */
                        adv_standalone_reload_zones(st);
                        adv_vault_clear_ids();
                        return;
                    } else {
                        snprintf(err, sizeof(err), "Wrong PIN (%u/10)", adv_opsec_wrong_count());
                        len = 0;
                        pin[0] = '\0';
                    }
                } else {
                    if (duress_setup) {
                        adv_opsec_set_duress(pin);
                        set_toast("Duress PIN ARMED (silent wipe)", 2600);
                    } else {
                        adv_opsec_set_pin(pin);
                        set_toast("Boot Security PIN ENABLED", 2600);
                    }
                    return;
                }
            }
        } else if (ch == '\b' && len > 0) {
            pin[--len] = '\0';
        } else if (ch == '`' && !lock_boot) {
            set_toast("PIN setup cancelled", 1600);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(35));
    }
}

static void handle_action(adv_action_t act)
{
    if (act == ADV_ACT_NONE) return;
    if (act >= ADV_ACT_TAB_0 && act <= ADV_ACT_TAB_6) {
        s_page = (int)(act - ADV_ACT_TAB_0);
        return;
    }
    if (act == ADV_ACT_NEXT) { s_page = (s_page + 1) % 7; return; }
    if (act == ADV_ACT_PREV) { s_page = (s_page + 6) % 7; return; }

    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(60)) != pdTRUE) return;
    gw_state_t *st = &s_state;

    if (act == ADV_ACT_MUTE) {
        st->geiger_audio = !st->geiger_audio;
        set_toast(st->geiger_audio ? "Geiger speaker: ON" : "Geiger speaker: MUTED", 2000);
    } else if (act == ADV_ACT_PRIVACY) {
        st->privacy_mode = !st->privacy_mode;
        set_toast(st->privacy_mode ? "Privacy Mode: MAC/SSID MASKED" : "Privacy Mode: OFF", 2200);
    } else if (act == ADV_ACT_VIEW && s_page == 3) {
        st->csi_view = (uint8_t)((st->csi_view + 1U) % 3U);
        static const char *vn[3] = {"CSI View: GRAPH", "CSI View: 4-Path SCOPE", "CSI View: VITALS (Exp)"};
        set_toast(vn[st->csi_view], 2200);
    } else if (act == ADV_ACT_WATCH && s_page == 4 && st->emitter_cnt > 0) {
        if (s_fox_cursor >= st->emitter_cnt) s_fox_cursor = 0;
        bool on = adv_opsec_toggle_watch(st->emitters[s_fox_cursor].mac);
        set_toast(on ? "Added to WATCH list!" : "Removed from WATCH list", 2000);
    } else if (act == ADV_ACT_IGNORE && s_page == 4 && st->emitter_cnt > 0) {
        if (s_fox_cursor >= st->emitter_cnt) s_fox_cursor = 0;
        bool on = adv_opsec_toggle_ignore(st->emitters[s_fox_cursor].mac);
        set_toast(on ? "Added to IGNORE list" : "Removed from IGNORE list", 2000);
    } else if (act == ADV_ACT_SIM) {
        handle_sim_cycle(st);
    } else if (act == ADV_ACT_ZONE) {
        handle_zone_save(st);
    } else if (act == ADV_ACT_UART_CYCLE) {
        handle_uart_cycle(st);
    } else if (act == ADV_ACT_STOP) {
        st->fox_active = false;
        if (st->c6_connected) adv_c6_link_send_cmd("CMD:FOX:OFF");
        set_toast("Foxhunt stopped", 2000);
    } else if (act == ADV_ACT_CLEAR && s_page == 3) {
        if (st->c6_connected) adv_c6_link_send_cmd("CMD:SENTRY:CLEAR");
        adv_standalone_clear_breaches(st);
        set_toast("Sentry breaches cleared", 2000);
    } else if (act == ADV_ACT_RECAL) {
        if (s_page == 3) {
            if (st->c6_connected) adv_c6_link_send_cmd("CMD:CSI_RECAL");
            adv_standalone_recal_motion();
            set_toast("Motion baseline recalibrated", 2000);
        } else {
            if (st->c6_connected) adv_c6_link_send_cmd("CMD:REBASE");
            adv_standalone_reset_baseline();
            set_toast("RF/GNSS baseline reset", 2000);
        }
    } else if (s_page == 2 && act == ADV_ACT_ENTER) {
        handle_zone_save(st);
    } else if (s_page == 3 && act == ADV_ACT_ENTER) {
        handle_sentry_toggle(st);
    } else if (s_page == 4) {
        int n = st->emitter_cnt;
        if (act == ADV_ACT_UP && n > 0) {
            s_fox_cursor = (s_fox_cursor + n - 1) % n;
        } else if (act == ADV_ACT_DOWN && n > 0) {
            s_fox_cursor = (s_fox_cursor + 1) % n;
        } else if (act == ADV_ACT_ENTER) {
            if (st->c6_connected && n == 0) {
                adv_c6_link_send_cmd("CMD:FOX:NEXT");
                set_toast("C6 Board: cycling Foxhunt target", 2000);
            } else if (n > 0) {
                if (s_fox_cursor >= n) s_fox_cursor = 0;
                const gw_emitter_t *em = &st->emitters[s_fox_cursor];
                st->fox_active = true;
                snprintf(st->fox_mac, sizeof(st->fox_mac), "%s", em->mac_str);
                snprintf(st->fox_label, sizeof(st->fox_label), "%s", em->label);
                st->fox_rssi = em->rssi;
                st->fox_peak = em->rssi;
                if (st->c6_connected) {
                    char cmd[40];
                    snprintf(cmd, sizeof(cmd), "CMD:FOX:MAC:%s", em->mac_str);
                    adv_c6_link_send_cmd(cmd);
                }
                char msg[40];
                snprintf(msg, sizeof(msg), "Foxhunt lock: %.14s", em->label);
                set_toast(msg, 2200);
            }
        }
    } else if (s_page == 6) {
        if (act == ADV_ACT_UP) {
            s_ctrl_cursor = (s_ctrl_cursor + ADV_CTRL_COUNT - 1) % ADV_CTRL_COUNT;
        } else if (act == ADV_ACT_DOWN) {
            s_ctrl_cursor = (s_ctrl_cursor + 1) % ADV_CTRL_COUNT;
        } else if (act == ADV_ACT_ENTER) {
            switch (s_ctrl_cursor) {
                case 0: handle_sim_cycle(st); break;
                case 1: handle_zone_save(st); break;
                case 2: handle_sentry_toggle(st); break;
                case 3:
                    st->geiger_audio = !st->geiger_audio;
                    set_toast(st->geiger_audio ? "Geiger speaker: ON" : "Geiger speaker: MUTED", 2000);
                    break;
                case 4:
                    st->privacy_mode = !st->privacy_mode;
                    set_toast(st->privacy_mode ? "Privacy Mode: MASKED" : "Privacy Mode: OFF", 2200);
                    break;
                case 5:
                    if (adv_opsec_pin_enabled()) {
                        adv_opsec_clear_pins();
                        set_toast("Security & Duress PINs cleared", 2200);
                    } else {
                        xSemaphoreGive(s_mtx);
                        run_pin_modal(false, false, st);
                        return;
                    }
                    break;
                case 6:
                    xSemaphoreGive(s_mtx);
                    run_pin_modal(false, true, st);
                    return;
                case 7: handle_uart_cycle(st); break;
                case 8:
                    if (st->c6_connected) {
                        st->ap_on = !st->ap_on;
                        adv_c6_link_send_cmd(st->ap_on ? "CMD:AP:on" : "CMD:AP:off");
                        set_toast(st->ap_on ? "C6 SoftAP: ON" : "C6 SoftAP: OFF", 2000);
                    } else {
                        set_toast("Attach C6 Board for SoftAP", 2000);
                    }
                    break;
                case 9:
                    if (st->c6_connected) {
                        const char *nxt = (strcmp(st->led_mode, "normal") == 0) ? "stealth"
                                        : (strcmp(st->led_mode, "stealth") == 0) ? "bright" : "normal";
                        snprintf(st->led_mode, sizeof(st->led_mode), "%s", nxt);
                        char cmd[24];
                        snprintf(cmd, sizeof(cmd), "CMD:LED:%s", nxt);
                        adv_c6_link_send_cmd(cmd);
                        char msg[32];
                        snprintf(msg, sizeof(msg), "C6 LED: %s", nxt);
                        set_toast(msg, 2000);
                    } else {
                        set_toast("Attach C6 Board for LEDs", 2000);
                    }
                    break;
                case 10:
                    if (st->c6_connected) adv_c6_link_send_cmd("CMD:REBASE");
                    adv_standalone_reset_baseline();
                    set_toast("RF/GNSS baseline reset", 2000);
                    break;
            }
        }
    }

    xSemaphoreGive(s_mtx);
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    memset(&s_state, 0, sizeof(s_state));
    s_mtx = xSemaphoreCreateMutex();

    ESP_LOGI(TAG, "Starting GhostWatch for M5Stack Cardputer-Adv (ESP32-S3)...");
    ESP_ERROR_CHECK(adv_display_init());
    adv_keyboard_init();
    adv_audio_init();

    /* Start OPSEC store, Wi-Fi scanner, native S3 CSI engine, & C6 UART probe while boot splash plays */
    adv_opsec_init();
    adv_standalone_init(&s_state);
    adv_csi_init();
    adv_c6_link_init(&s_state, s_mtx);

    /* Animated ~4.9s cyberpunk glitch splash: Rabbit-Labs -> Anubis -> 2.75s GhostWatch hold (any key skips) */
    const int splash_frames = 145;
    for (int f = 0; f < splash_frames; f++) {
        adv_ui_splash(f, splash_frames);
        if (adv_keyboard_poll() != ADV_ACT_NONE) break;
        vTaskDelay(pdMS_TO_TICKS(34));
    }

    if (adv_opsec_pin_enabled()) {
        run_pin_modal(true, false, &s_state);
    }

    set_toast("GhostWatch Ready - Probing C6 UART...", 3000);

    static gw_state_t snap;
    static vault_state_t vsnap;
    int64_t last_1hz_ms = 0;
    int64_t last_hop_ms = 0;

    while (1) {
        /* Drain pending key presses */
        for (int k = 0; k < 4; k++) {
            adv_action_t act = adv_keyboard_poll();
            if (act == ADV_ACT_NONE) break;
            if (s_in_vault) {
                handle_vault_action(act);
            } else {
                if (check_konami(act)) {
                    enter_vault();
                    break;
                }
                handle_action(act);
            }
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        bool alert_beep = false;

        if (s_in_vault && (now_ms - last_hop_ms) >= 260) {
            last_hop_ms = now_ms;
            adv_vault_hop_tick();
        }

        if ((now_ms - last_1hz_ms) >= 1000) {
            last_1hz_ms = now_ms;
            /* Automatically engage native ESP32-S3 hardware CSI on Page 3 or when Sentry is armed (Standalone) */
            bool want_s3_csi = !s_in_vault && !s_state.c6_connected &&
                               (s_page == 3 || adv_standalone_is_sentry_armed());
            if (want_s3_csi != adv_csi_is_active()) {
                adv_csi_set_active(want_s3_csi, adv_standalone_best_channel());
            }
            if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (!s_state.c6_connected) {
                    alert_beep = adv_standalone_step_1hz(&s_state);
                } else {
                    adv_standalone_refresh_emitters(&s_state);
                }
                snap = s_state;
                xSemaphoreGive(s_mtx);
            }
            if (s_in_vault && adv_vault_step_1hz(&snap)) {
                alert_beep = true;
                set_toast("IDS ALERT: Wi-Fi Attack Detected!", 4000);
            }
            if (alert_beep) {
                if (!s_in_vault) set_toast("ALERT: Threat / Breach detected!", 3500);
                adv_audio_alert_beep(snap.geiger_audio);
            }
        }

        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(40)) == pdTRUE) {
            snap = s_state;
            xSemaphoreGive(s_mtx);
        }

        adv_audio_geiger_tick(snap.geiger_audio, snap.fox_active, snap.fox_rssi);

        if (!s_blackout) {
            const char *toast = (now_ms < s_toast_until_ms) ? s_toast : "";
            if (s_in_vault) {
                adv_vault_get_snapshot(&vsnap);
                adv_ui_render_vault(&snap, &vsnap, s_vault_tool, s_vault_cursor, toast);
            } else {
                adv_ui_render(&snap, s_page, s_fox_cursor, s_ctrl_cursor, toast);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(80));
    }
}
