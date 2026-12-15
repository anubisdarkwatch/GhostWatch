#include <stdio.h>
#include <string.h>
#include "adv_audio.h"
#include "adv_c6_link.h"
#include "adv_display.h"
#include "adv_keyboard.h"
#include "adv_standalone.h"
#include "adv_ui.h"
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
                case 4: handle_uart_cycle(st); break;
                case 5:
                    if (st->c6_connected) {
                        st->ap_on = !st->ap_on;
                        adv_c6_link_send_cmd(st->ap_on ? "CMD:AP:on" : "CMD:AP:off");
                        set_toast(st->ap_on ? "C6 SoftAP: ON" : "C6 SoftAP: OFF", 2000);
                    } else {
                        set_toast("Attach C6 Board for SoftAP", 2000);
                    }
                    break;
                case 6:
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
                case 7:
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

    /* Start background Wi-Fi scanner & C6 UART probe while animated boot splash plays */
    adv_standalone_init(&s_state);
    adv_c6_link_init(&s_state, s_mtx);

    /* Animated ~4.9s cyberpunk glitch splash: Rabbit-Labs -> Anubis -> 2.75s GhostWatch hold (any key skips) */
    const int splash_frames = 145;
    for (int f = 0; f < splash_frames; f++) {
        adv_ui_splash(f, splash_frames);
        if (adv_keyboard_poll() != ADV_ACT_NONE) break;
        vTaskDelay(pdMS_TO_TICKS(34));
    }

    set_toast("GhostWatch Ready - Probing C6 UART...", 3000);

    static gw_state_t snap;
    int64_t last_1hz_ms = 0;

    while (1) {
        /* Drain pending key presses */
        for (int k = 0; k < 4; k++) {
            adv_action_t act = adv_keyboard_poll();
            if (act == ADV_ACT_NONE) break;
            handle_action(act);
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        bool alert_beep = false;

        if ((now_ms - last_1hz_ms) >= 1000) {
            last_1hz_ms = now_ms;
            if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (!s_state.c6_connected) {
                    alert_beep = adv_standalone_step_1hz(&s_state);
                } else {
                    adv_standalone_refresh_emitters(&s_state);
                }
                xSemaphoreGive(s_mtx);
            }
            if (alert_beep) {
                set_toast("ALERT: Threat / Breach detected!", 3500);
                adv_audio_alert_beep(s_state.geiger_audio);
            }
        }

        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(40)) == pdTRUE) {
            snap = s_state;
            xSemaphoreGive(s_mtx);
        }

        adv_audio_geiger_tick(snap.geiger_audio, snap.fox_active, snap.fox_rssi);

        const char *toast = (now_ms < s_toast_until_ms) ? s_toast : "";
        adv_ui_render(&snap, s_page, s_fox_cursor, s_ctrl_cursor, toast);

        vTaskDelay(pdMS_TO_TICKS(80));
    }
}
