#include "adv_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "adv_c6_link.h"
#include "adv_display.h"

/* Dark Tactical Palette (matching GhostWatch Cardputer Zero) */
#define COL_BG       adv_rgb(8, 13, 22)
#define COL_PANEL    adv_rgb(16, 25, 42)
#define COL_PANEL_HI adv_rgb(26, 42, 72)
#define COL_BAR_BG   adv_rgb(12, 19, 34)
#define COL_BORDER   adv_rgb(36, 54, 84)
#define COL_TEXT     adv_rgb(232, 240, 252)
#define COL_MUTED    adv_rgb(130, 148, 176)
#define COL_CYAN     adv_rgb(56, 189, 248)
#define COL_EMERALD  adv_rgb(16, 185, 129)
#define COL_AMBER    adv_rgb(245, 158, 11)
#define COL_ORANGE   adv_rgb(249, 115, 22)
#define COL_RED      adv_rgb(239, 68, 68)
#define COL_PURPLE   adv_rgb(167, 139, 250)
#define COL_WHITE    adv_rgb(255, 255, 255)
#define COL_DIM_BAR  adv_rgb(22, 34, 52)
#define COL_FILL_C   adv_rgb(16, 46, 70)
#define COL_FILL_R   adv_rgb(58, 22, 30)

static const char *s_lvl_names[4] = {"NOMINAL", "ADVISORY", "WARNING", "CRITICAL"};
static const char *s_page_short[7] = {"1/7 SENT", "2/7 SPEC", "3/7 SKY", "4/7 CSI", "5/7 FOX", "6/7 DRN", "7/7 CTRL"};
static const char *s_page_hints[7] = {
    "1-7:Tab ,/.:Pg S:Sim Z:Zone U:UART",
    "1-7:Tab ,/.:Pg S:Sim R:Reset",
    "1-7:Tab ,/.:Pg Z/Ent:SaveZone S:Sim",
    "Ent:Arm/Dis R:Recal C:Clr ,/.:Pg",
    ";/.:Sel Ent:Lock M:Mute X:Stop",
    "1-7:Tab ,/.:Pg S:DroneSim U:UART",
    ";/.:Move Ent:Toggle/Run ,/.:Pg",
};

static uint16_t level_color(uint8_t lvl)
{
    switch (lvl) {
        case 3:  return COL_RED;
        case 2:  return COL_ORANGE;
        case 1:  return COL_AMBER;
        default: return COL_EMERALD;
    }
}

static void clip_copy(char *dst, size_t dst_sz, const char *src, size_t max_chars)
{
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t lim = (max_chars < dst_sz - 1) ? max_chars : (dst_sz - 1);
    size_t n = strlen(src);
    if (n <= lim) {
        memcpy(dst, src, n + 1);
    } else if (lim >= 2) {
        memcpy(dst, src, lim - 1);
        dst[lim - 1] = '~';
        dst[lim] = '\0';
    } else {
        dst[0] = '\0';
    }
}

static void draw_topbar(const gw_state_t *st, int page)
{
    adv_display_fill_rect(0, 0, ADV_LCD_W, 13, COL_BAR_BG);
    adv_display_hline(0, 13, ADV_LCD_W, COL_BORDER);
    adv_display_text(3, 3, "GW", COL_CYAN, 1);

    int x = 18;
    if (st->c6_connected) {
        x += adv_display_pill(x, 1, "C6 BOARD", COL_BG, COL_EMERALD, 3, 11) + 3;
    } else {
        x += adv_display_pill(x, 1, "STDALONE", COL_BG, COL_CYAN, 3, 11) + 3;
    }

    char badge[24];
    if (st->zone_conflict && st->zone_name[0]) {
        snprintf(badge, sizeof(badge), "ZN:%.6s!", st->zone_name);
        adv_display_pill(x, 1, badge, COL_WHITE, COL_RED, 3, 11);
    } else if (strcmp(st->sim_mode, "off") != 0) {
        snprintf(badge, sizeof(badge), "SIM:%.5s", st->sim_mode);
        adv_display_pill(x, 1, badge, COL_BG, COL_AMBER, 3, 11);
    } else if (st->zone_name[0]) {
        snprintf(badge, sizeof(badge), "ZN:%.5s %u%%", st->zone_name, st->zone_pct);
        adv_display_pill(x, 1, badge, COL_BG, COL_EMERALD, 3, 11);
    }

    const char *pt = s_page_short[page % 7];
    int tw = adv_display_text_w(pt, 1);
    adv_display_text(ADV_LCD_W - tw - 3, 3, pt, COL_MUTED, 1);
}

static void draw_bottombar(int page, const char *toast)
{
    adv_display_fill_rect(0, 124, ADV_LCD_W, 11, COL_BAR_BG);
    adv_display_hline(0, 124, ADV_LCD_W, COL_BORDER);
    char buf[42];
    if (toast && toast[0]) {
        clip_copy(buf, sizeof(buf), toast, 38);
        adv_display_text(4, 126, buf, COL_AMBER, 1);
    } else {
        clip_copy(buf, sizeof(buf), s_page_hints[page % 7], 38);
        adv_display_text(4, 126, buf, COL_MUTED, 1);
    }
}

/* ── Page 0: SENTINEL ──────────────────────────────────────────────────────── */
static void draw_sentinel(const gw_state_t *st)
{
    uint8_t lvl = st->level > 3 ? 3 : st->level;
    uint16_t col = level_color(lvl);

    /* Top Hero Card */
    adv_display_fill_rrect(4, 16, 232, 36, COL_PANEL);
    adv_display_rrect(4, 16, 232, 36, lvl >= 2 ? col : COL_BORDER);
    adv_display_pill(8, 20, s_lvl_names[lvl], lvl == 3 ? COL_WHITE : COL_BG, col, 4, 13);

    char buf[32];
    snprintf(buf, sizeof(buf), "%u%%", st->score);
    adv_display_text(66, 20, buf, col, 2);

    snprintf(buf, sizeof(buf), "SV:%2u SNR:%4.1f", st->sats, st->snr_mean);
    adv_display_text(132, 20, buf, COL_TEXT, 1);
    snprintf(buf, sizeof(buf), "W:%2u B:%2u J:%2u%%", st->wifi_cnt, st->ble_cnt, st->jacc_pct);
    adv_display_text(132, 30, buf, st->cam_suspects ? COL_RED : COL_MUTED, 1);

    /* Threat bar */
    adv_display_fill_rrect(8, 43, 224, 5, COL_BG);
    int fw = (224 * (st->score > 100 ? 100 : st->score)) / 100;
    if (fw > 2) adv_display_fill_rrect(8, 43, fw, 5, col);

    /* 6-Sensor Mini Cards */
    static const char *lbls[6] = {"RF", "KIN", "SNR", "CLK", "CON", "JAM"};
    uint8_t vals[6] = {st->s_rf, st->s_kin, st->s_snr, st->s_clk, st->s_con, st->s_jam};
    for (int i = 0; i < 6; i++) {
        int x0 = 4 + i * 39;
        uint8_t v = vals[i] > 100 ? 100 : vals[i];
        uint16_t vc = v >= 70 ? COL_RED : (v >= 35 ? COL_AMBER : COL_EMERALD);
        adv_display_fill_rrect(x0, 56, 36, 46, COL_PANEL);
        adv_display_rrect(x0, 56, 36, 46, v >= 45 ? vc : COL_BORDER);
        adv_display_text(x0 + 4, 59, lbls[i], COL_MUTED, 1);
        adv_display_fill_rect(x0 + 5, 69, 26, 21, COL_BG);
        int gh = (21 * v) / 100;
        if (gh > 0) adv_display_fill_rect(x0 + 5, 90 - gh, 26, gh, vc);
        snprintf(buf, sizeof(buf), "%3u", v);
        adv_display_text(x0 + 9, 93, buf, v > 0 ? vc : COL_TEXT, 1);
    }

    /* Summary strip */
    adv_display_fill_rrect(4, 105, 232, 16, COL_PANEL);
    adv_display_rrect(4, 105, 232, 16, COL_BORDER);
    adv_display_fill_circle(11, 113, 3, col);
    char sum[40];
    clip_copy(sum, sizeof(sum), st->summary, 35);
    adv_display_text(19, 110, sum, COL_TEXT, 1);
}

/* ── Page 1: 2.4G SPECTRUM ─────────────────────────────────────────────────── */
static void draw_spectrum(const gw_state_t *st)
{
    adv_display_text(5, 16, "2.4G SPEC (11-26)", COL_TEXT, 1);
    char buf[32];
    snprintf(buf, sizeof(buf), "PK:%d d:%+.1f", (int)st->ed_peak_dbm, st->ed_delta_db);
    uint16_t dcol = st->ed_delta_db >= 14.0f ? COL_RED : (st->ed_delta_db >= 8.0f ? COL_AMBER : COL_CYAN);
    int tw = adv_display_text_w(buf, 1);
    adv_display_text(ADV_LCD_W - tw - 4, 16, buf, dcol, 1);

    /* Chart panel */
    adv_display_fill_rrect(4, 26, 232, 78, COL_PANEL);
    adv_display_rrect(4, 26, 232, 78, COL_BORDER);

    const int py0 = 31, py1 = 92;
    static const int grid_db[3] = {-90, -60, -30};
    for (int g = 0; g < 3; g++) {
        float frac = (float)(grid_db[g] + 96) / 76.0f;
        int yy = py1 - (int)(frac * (py1 - py0));
        adv_display_hline(26, yy, 206, COL_DIM_BAR);
        snprintf(buf, sizeof(buf), "%d", grid_db[g]);
        adv_display_text(6, yy - 3, buf, COL_MUTED, 1);
    }

    for (int i = 0; i < 16; i++) {
        int db = st->ed_dbm[i];
        if (db < -96) db = -96;
        if (db > -20) db = -20;
        float base = st->ed_base[i];
        if (base < -96.0f) base = -96.0f;
        if (base > -20.0f) base = -20.0f;
        float delta = (float)db - base;

        int bh = (int)(((float)(db + 96) / 76.0f) * (py1 - py0));
        if (bh < 2) bh = 2;
        int x0 = 27 + i * 13;
        uint16_t bcol = (delta >= 14.0f || db >= -46) ? COL_RED
                      : (delta >= 8.0f  || db >= -60) ? COL_AMBER
                      : (db >= -76) ? COL_CYAN : COL_EMERALD;
        adv_display_fill_rect(x0, py1 - bh, 10, bh, bcol);

        int by = py1 - (int)(((base + 96.0f) / 76.0f) * (py1 - py0));
        adv_display_hline(x0 - 1, by, 12, COL_WHITE);

        if (i == 0 || i == 5 || i == 10 || i == 15) {
            snprintf(buf, sizeof(buf), "%d", 11 + i);
            adv_display_text(x0, py1 + 2, buf, COL_MUTED, 1);
        }
    }

    /* Footer pills */
    int x = 4;
    snprintf(buf, sizeof(buf), "W:%u", st->wifi_cnt);
    x += adv_display_pill(x, 108, buf, COL_CYAN, COL_PANEL, 4, 13) + 4;
    snprintf(buf, sizeof(buf), "B:%u", st->ble_cnt);
    x += adv_display_pill(x, 108, buf, COL_PURPLE, COL_PANEL, 4, 13) + 4;
    snprintf(buf, sizeof(buf), "15.4:%u", st->i154_cnt);
    x += adv_display_pill(x, 108, buf, COL_EMERALD, COL_PANEL, 4, 13) + 4;
    snprintf(buf, sizeof(buf), "JAM:%u%%", st->s_jam);
    uint16_t jcol = st->s_jam >= 60 ? COL_RED : (st->s_jam >= 30 ? COL_AMBER : COL_EMERALD);
    adv_display_pill(x, 108, buf, jcol, COL_PANEL, 4, 13);
}

/* ── Page 2: SKYPLOT & RF ZONE ─────────────────────────────────────────────── */
static void draw_skyplot(const gw_state_t *st)
{
    /* Polar radar left */
    adv_display_fill_rrect(4, 16, 106, 105, COL_PANEL);
    adv_display_rrect(4, 16, 106, 105, COL_BORDER);
    const int cx = 57, cy = 69, R = 41;
    adv_display_circle(cx, cy, R, COL_BORDER);
    adv_display_circle(cx, cy, (R * 2) / 3, COL_DIM_BAR);
    adv_display_circle(cx, cy, R / 3, COL_DIM_BAR);
    adv_display_hline(cx - R, cy, R * 2, COL_DIM_BAR);
    adv_display_vline(cx, cy - R, R * 2, COL_DIM_BAR);
    adv_display_text(cx - 2, cy - R - 9, "N", COL_CYAN, 1);
    adv_display_text(cx - 2, cy + R + 2, "S", COL_MUTED, 1);
    adv_display_text(cx + R + 3, cy - 3, "E", COL_MUTED, 1);
    adv_display_text(cx - R - 8, cy - 3, "W", COL_MUTED, 1);

    char buf[28];
    for (uint8_t i = 0; i < st->sky_cnt && i < GW_MAX_SATS; i++) {
        const gw_sat_t *sat = &st->sky_sats[i];
        int el = sat->el < 0 ? 0 : (sat->el > 90 ? 90 : sat->el);
        float rad = (float)R * (float)(90 - el) / 90.0f;
        float ang = ((float)sat->az - 90.0f) * 0.01745329f;
        int sx = cx + (int)(rad * cosf(ang));
        int sy = cy + (int)(rad * sinf(ang));
        uint16_t scol = (sat->constell == 'R') ? COL_AMBER
                      : (sat->constell == 'E') ? COL_EMERALD
                      : (sat->constell == 'B') ? COL_PURPLE : COL_CYAN;
        int dr = sat->snr >= 35 ? 3 : 2;
        adv_display_fill_circle(sx, sy, dr, scol);
        if (sat->snr >= 30) {
            snprintf(buf, sizeof(buf), "%u", sat->prn);
            adv_display_text(sx + 4, sy - 3, buf, COL_TEXT, 1);
        }
    }
    if (st->sky_cnt == 0) {
        adv_display_text(28, 65, "NO SATS", COL_MUTED, 1);
    }

    /* Right Top: GNSS Fix */
    adv_display_fill_rrect(114, 16, 122, 52, COL_PANEL);
    adv_display_rrect(114, 16, 122, 52, COL_BORDER);
    if (strcmp(st->sim_mode, "off") != 0) {
        snprintf(buf, sizeof(buf), "SIM:%.5s", st->sim_mode);
        adv_display_pill(118, 20, buf, COL_BG, COL_AMBER, 3, 11);
    } else if (st->has_fix) {
        adv_display_pill(118, 20, "3D FIX", COL_BG, COL_EMERALD, 3, 11);
    } else {
        adv_display_pill(118, 20, "NO FIX", COL_TEXT, COL_BORDER, 3, 11);
    }
    snprintf(buf, sizeof(buf), "SV:%2u", st->sats);
    adv_display_text(196, 22, buf, COL_CYAN, 1);

    if (st->has_fix && (st->lat != 0.0 || st->lon != 0.0)) {
        snprintf(buf, sizeof(buf), "LA:%9.5f", st->lat);
        adv_display_text(118, 36, buf, COL_TEXT, 1);
        snprintf(buf, sizeof(buf), "LO:%9.5f", st->lon);
        adv_display_text(118, 46, buf, COL_TEXT, 1);
        snprintf(buf, sizeof(buf), "SNR:%4.1f SD:%3.1f", st->snr_mean, st->snr_sd);
        adv_display_text(118, 57, buf, COL_MUTED, 1);
    } else {
        adv_display_text(118, 36, st->c6_connected ? "C6 acquiring GPS" : "Attach C6 Board", COL_MUTED, 1);
        adv_display_text(118, 46, "or press S: Sim", COL_MUTED, 1);
        snprintf(buf, sizeof(buf), "SNR:%4.1f J:%u%%", st->snr_mean, st->jacc_pct);
        adv_display_text(118, 57, buf, COL_CYAN, 1);
    }

    /* Right Bottom: RF Zone */
    adv_display_fill_rrect(114, 72, 122, 49, COL_PANEL);
    adv_display_rrect(114, 72, 122, 49, st->zone_conflict ? COL_RED : COL_BORDER);
    adv_display_text(118, 76, "RF ZONE ANCHOR", COL_CYAN, 1);
    if (st->zone_conflict) {
        snprintf(buf, sizeof(buf), "SPOOF! %.6s", st->zone_name);
        adv_display_pill(118, 86, buf, COL_WHITE, COL_RED, 3, 11);
    } else if (st->zone_name[0]) {
        snprintf(buf, sizeof(buf), "%.7s %u%%", st->zone_name, st->zone_pct);
        adv_display_pill(118, 86, buf, COL_BG, COL_EMERALD, 3, 11);
    } else {
        adv_display_text(118, 88, "Unmapped area", COL_MUTED, 1);
    }
    snprintf(buf, sizeof(buf), "Saved: %u/8", st->zone_saved_cnt);
    adv_display_text(118, 101, buf, COL_TEXT, 1);
    adv_display_text(118, 111, "G", COL_CYAN, 1);
    adv_display_text(132, 111, "R", COL_AMBER, 1);
    adv_display_text(146, 111, "E", COL_EMERALD, 1);
    adv_display_text(160, 111, "B", COL_PURPLE, 1);
}

/* ── Page 3: CSI SENTRY ────────────────────────────────────────────────────── */
static void draw_sentry(const gw_state_t *st)
{
    char lbl[16];
    uint16_t fg = COL_TEXT, bg = COL_BORDER;
    if (st->sentry_state == 11) {
        snprintf(lbl, sizeof(lbl), "BREACH!"); fg = COL_WHITE; bg = COL_RED;
    } else if (st->sentry_state == 10) {
        snprintf(lbl, sizeof(lbl), "ARMED"); fg = COL_BG; bg = COL_EMERALD;
    } else if (st->sentry_state >= 1 && st->sentry_state <= 5) {
        snprintf(lbl, sizeof(lbl), "ARM %us", st->sentry_state); fg = COL_BG; bg = COL_AMBER;
    } else {
        snprintf(lbl, sizeof(lbl), "DISARMED"); fg = COL_TEXT; bg = COL_BORDER;
    }
    adv_display_pill(4, 16, lbl, fg, bg, 4, 13);

    char buf[32];
    snprintf(buf, sizeof(buf), "MOT:%3u%%", st->csi_mot);
    adv_display_text(68, 19, buf, st->csi_mot >= st->csi_thresh ? COL_RED : COL_CYAN, 1);
    snprintf(buf, sizeof(buf), "THR:%2u%%", st->csi_thresh);
    adv_display_text(124, 19, buf, COL_AMBER, 1);
    snprintf(buf, sizeof(buf), "BR:%u", st->breach_cnt);
    adv_display_text(182, 19, buf, st->breach_cnt ? COL_RED : COL_MUTED, 1);

    /* Sparkline graph */
    const int gx0 = 4, gy0 = 33, gw = 232, gh = 69;
    adv_display_fill_rrect(gx0, gy0, gw, gh, COL_PANEL);
    adv_display_rrect(gx0, gy0, gw, gh, st->sentry_state == 11 ? COL_RED : COL_BORDER);

    const char *mtag = st->c6_connected ? "WiFi6-CSI" : "AP-RSSI";
    adv_display_text(gx0 + gw - adv_display_text_w(mtag, 1) - 5, gy0 + 3, mtag, COL_MUTED, 1);

    int ty = (gy0 + gh - 4) - ((int)st->csi_thresh * (gh - 10)) / 100;
    for (int xx = gx0 + 5; xx < gx0 + gw - 6; xx += 6) {
        adv_display_hline(xx, ty, 3, COL_AMBER);
    }

    if (st->csi_hist_len >= 2) {
        int n = st->csi_hist_len;
        uint16_t fcol = (st->sentry_state == 11) ? COL_FILL_R : COL_FILL_C;
        uint16_t lcol = (st->sentry_state == 11) ? COL_RED : COL_CYAN;
        int prev_x = 0, prev_y = 0;
        for (int i = 0; i < n; i++) {
            int px = gx0 + 5 + (i * (gw - 10)) / (n - 1);
            int v = st->csi_hist[i] > 100 ? 100 : st->csi_hist[i];
            int py = (gy0 + gh - 4) - (v * (gh - 10)) / 100;
            adv_display_vline(px, py, (gy0 + gh - 3) - py, fcol);
            if (i > 0) adv_display_line(prev_x, prev_y, px, py, lcol);
            prev_x = px; prev_y = py;
        }
    }

    /* Bottom breach log */
    adv_display_fill_rrect(4, 105, 232, 16, COL_PANEL);
    adv_display_rrect(4, 105, 232, 16, COL_BORDER);
    if (st->breach_log_cnt > 0) {
        const gw_breach_t *b = &st->breach_log[st->breach_log_cnt - 1];
        snprintf(buf, sizeof(buf), "Last breach: T+%lus (%u%%)", (unsigned long)b->uptime_s, b->peak);
        adv_display_text(10, 110, buf, COL_RED, 1);
    } else if (st->sentry_state == 10) {
        adv_display_text(10, 110, "Perimeter armed & quiet...", COL_EMERALD, 1);
    } else {
        adv_display_text(10, 110, "Enter: ARM 5s countdown tripwire", COL_MUTED, 1);
    }
}

/* ── Page 4: FOXHUNT & CAMERA DETECTOR ─────────────────────────────────────── */
static void draw_foxhunt(const gw_state_t *st, int cursor)
{
    adv_display_fill_rrect(4, 16, 232, 41, COL_PANEL);
    adv_display_rrect(4, 16, 232, 41, st->fox_active ? COL_CYAN : COL_BORDER);
    adv_display_pill(206, 19, st->geiger_audio ? "SND" : "MUT",
                     st->geiger_audio ? COL_BG : COL_TEXT,
                     st->geiger_audio ? COL_EMERALD : COL_MUTED, 3, 11);

    char buf[44];
    if (st->fox_active) {
        char lbl[14];
        clip_copy(lbl, sizeof(lbl), st->fox_label[0] ? st->fox_label : "TARGET", 11);
        snprintf(buf, sizeof(buf), "LOCK:%s %s", lbl, st->fox_mac[0] ? st->fox_mac + 9 : "");
        adv_display_text(8, 20, buf, COL_CYAN, 1);
        uint16_t rcol = st->fox_rssi >= -50 ? COL_RED : (st->fox_rssi >= -68 ? COL_AMBER : COL_EMERALD);
        snprintf(buf, sizeof(buf), "%d dBm", (int)st->fox_rssi);
        adv_display_text(8, 32, buf, rcol, 1);
        snprintf(buf, sizeof(buf), "PK:%d  PPS:%u", (int)st->fox_peak, st->fox_pps);
        adv_display_text(74, 32, buf, COL_TEXT, 1);

        /* 20 crisp LED Geiger segments */
        adv_display_fill_rrect(8, 44, 224, 9, COL_BG);
        int clamped = st->fox_rssi < -95 ? -95 : (st->fox_rssi > -30 ? -30 : st->fox_rssi);
        int lit = ((clamped + 95) * 20) / 65;
        for (int s = 0; s < 20; s++) {
            uint16_t sc = (s < lit) ? (s < 8 ? COL_EMERALD : (s < 14 ? COL_AMBER : COL_RED)) : COL_DIM_BAR;
            adv_display_fill_rect(10 + s * 11, 46, 9, 5, sc);
        }
        int pkc = st->fox_peak < -95 ? -95 : (st->fox_peak > -30 ? -30 : st->fox_peak);
        int px = 10 + ((pkc + 95) * 218) / 65;
        adv_display_vline(px, 43, 11, COL_WHITE);
    } else {
        adv_display_text(8, 20, "FOXHUNT STANDBY - Sel + Enter", COL_TEXT, 1);
        snprintf(buf, sizeof(buf), "Cam Suspects:%u  Top:%u%%", st->cam_suspects, st->top_cam_score);
        adv_display_text(8, 32, buf, st->cam_suspects ? COL_AMBER : COL_MUTED, 1);
        adv_display_fill_rrect(8, 44, 224, 9, COL_BG);
    }

    /* Emitter list (4 visible rows) */
    adv_display_fill_rrect(4, 60, 232, 61, COL_PANEL);
    adv_display_rrect(4, 60, 232, 61, COL_BORDER);
    if (st->emitter_cnt == 0) {
        adv_display_text(16, 86, "Scanning 2.4G Wi-Fi emitters...", COL_MUTED, 1);
        return;
    }

    int n = st->emitter_cnt;
    if (cursor < 0) cursor = 0;
    if (cursor >= n) cursor = n - 1;
    int start = cursor - 1;
    if (start > n - 4) start = n - 4;
    if (start < 0) start = 0;

    for (int r = 0; r < 4 && (start + r) < n; r++) {
        int idx = start + r;
        const gw_emitter_t *em = &st->emitters[idx];
        int ry = 63 + r * 14;
        bool sel = (idx == cursor);
        if (sel) {
            adv_display_fill_rrect(7, ry, 226, 13, COL_PANEL_HI);
            adv_display_rrect(7, ry, 226, 13, COL_CYAN);
        }
        adv_display_pill(9, ry + 1, em->proto == 0 ? "W" : "B", COL_BG,
                         em->proto == 0 ? COL_CYAN : COL_PURPLE, 2, 11);
        char nm[14];
        clip_copy(nm, sizeof(nm), em->label, 12);
        adv_display_text(25, ry + 3, nm, sel ? COL_WHITE : COL_TEXT, 1);
        if (em->cam_score >= 35) {
            snprintf(buf, sizeof(buf), "C%u", em->cam_score);
            adv_display_pill(110, ry + 1, buf, em->cam_score >= 55 ? COL_WHITE : COL_BG,
                             em->cam_score >= 55 ? COL_RED : COL_AMBER, 3, 11);
        } else {
            adv_display_text(106, ry + 3, em->mac_str + 9, COL_MUTED, 1);
        }
        snprintf(buf, sizeof(buf), "C%02u", em->channel);
        adv_display_text(164, ry + 3, buf, COL_MUTED, 1);
        uint16_t rc = em->rssi >= -60 ? COL_EMERALD : (em->rssi >= -78 ? COL_AMBER : COL_MUTED);
        snprintf(buf, sizeof(buf), "%4ddB", (int)em->rssi);
        adv_display_text(192, ry + 3, buf, rc, 1);
    }
}

/* ── Page 5: DRONES & C6 LINK ──────────────────────────────────────────────── */
static void draw_drones_shadow(const gw_state_t *st)
{
    char buf[40];
    adv_display_fill_rrect(4, 16, 232, 50, COL_PANEL);
    adv_display_rrect(4, 16, 232, 50, st->drone_cnt ? COL_ORANGE : COL_BORDER);
    snprintf(buf, sizeof(buf), "DRONE REMOTE ID (%u)", st->drone_cnt);
    adv_display_text(9, 20, buf, st->drone_cnt ? COL_ORANGE : COL_CYAN, 1);
    if (st->drone_cnt > 0 && st->drone_top.uas_id[0]) {
        adv_display_text(9, 34, st->drone_top.uas_id, COL_WHITE, 1);
        snprintf(buf, sizeof(buf), "DIST:%dm  AGL:%dm  %ddBm",
                 (int)st->drone_top.dist_m, (int)st->drone_top.agl_m, (int)st->drone_top.rssi);
        adv_display_text(9, 48, buf, COL_AMBER, 1);
    } else {
        adv_display_text(9, 34, "No ASTM F3411 RID beacons.", COL_MUTED, 1);
        adv_display_text(9, 48, "S: Drone Sim  |  Attach C6 Board", COL_MUTED, 1);
    }

    adv_display_fill_rrect(4, 70, 232, 51, COL_PANEL);
    adv_display_rrect(4, 70, 232, 51, st->shadow_cnt ? COL_RED : COL_BORDER);
    snprintf(buf, sizeof(buf), "SHADOW (%u)  |  C6 UART LINK", st->shadow_cnt);
    adv_display_text(9, 74, buf, COL_PURPLE, 1);
    snprintf(buf, sizeof(buf), "Mode: %s  Pin: %s",
             adv_c6_uart_name(st->uart_preset), adv_c6_uart_name(st->uart_active));
    adv_display_text(9, 89, buf, COL_TEXT, 1);
    adv_display_text(9, 103,
                     st->c6_connected ? "C6 BOARD LINKED @ 115200" : "Probing EXT 13/15 & Grove (U=set)",
                     st->c6_connected ? COL_EMERALD : COL_AMBER, 1);
}

/* ── Page 6: CONTROL ───────────────────────────────────────────────────────── */
static void draw_control(const gw_state_t *st, int cursor)
{
    static const char *names[ADV_CTRL_COUNT] = {
        "Sim Mode",
        "Save RF Zone",
        "CSI Sentry",
        "Geiger Audio",
        "C6 UART Pins",
        "C6 SoftAP",
        "C6 LED Mode",
        "Reset Baseline",
    };

    adv_display_fill_rrect(4, 16, 232, 105, COL_PANEL);
    adv_display_rrect(4, 16, 232, 105, COL_BORDER);

    if (cursor < 0) cursor = 0;
    if (cursor >= ADV_CTRL_COUNT) cursor = ADV_CTRL_COUNT - 1;
    int start = cursor - 2;
    if (start > ADV_CTRL_COUNT - 6) start = ADV_CTRL_COUNT - 6;
    if (start < 0) start = 0;

    char val[24];
    for (int r = 0; r < 6; r++) {
        int idx = start + r;
        int ry = 20 + r * 16;
        bool sel = (idx == cursor);
        if (sel) {
            adv_display_fill_rrect(8, ry, 224, 15, COL_PANEL_HI);
            adv_display_rrect(8, ry, 224, 15, COL_CYAN);
        }
        adv_display_text(13, ry + 4, names[idx], sel ? COL_WHITE : COL_TEXT, 1);

        uint16_t vc = COL_CYAN;
        switch (idx) {
            case 0:
                snprintf(val, sizeof(val), "%s", st->sim_mode);
                vc = strcmp(st->sim_mode, "off") != 0 ? COL_AMBER : COL_CYAN;
                break;
            case 1:
                snprintf(val, sizeof(val), "%u/8", st->zone_saved_cnt);
                break;
            case 2:
                snprintf(val, sizeof(val), "%s",
                         st->sentry_state >= 10 ? "ARMED" : (st->sentry_state ? "ARMING" : "OFF"));
                vc = st->sentry_state >= 10 ? COL_EMERALD : COL_MUTED;
                break;
            case 3:
                snprintf(val, sizeof(val), "%s", st->geiger_audio ? "ON" : "MUTED");
                vc = st->geiger_audio ? COL_EMERALD : COL_MUTED;
                break;
            case 4:
                snprintf(val, sizeof(val), "%s", adv_c6_uart_name(st->uart_preset));
                vc = st->c6_connected ? COL_EMERALD : COL_AMBER;
                break;
            case 5:
                snprintf(val, sizeof(val), "%s", st->c6_connected ? (st->ap_on ? "ON" : "OFF") : "C6 ONLY");
                vc = st->c6_connected ? (st->ap_on ? COL_EMERALD : COL_MUTED) : COL_MUTED;
                break;
            case 6:
                snprintf(val, sizeof(val), "%s", st->c6_connected ? st->led_mode : "C6 ONLY");
                vc = st->c6_connected ? COL_CYAN : COL_MUTED;
                break;
            default:
                snprintf(val, sizeof(val), "RUN");
                break;
        }
        int tw = adv_display_text_w(val, 1);
        adv_display_text(227 - tw, ry + 4, val, vc, 1);
    }
}

void adv_ui_render(
    const gw_state_t *st,
    int page,
    int fox_cursor,
    int ctrl_cursor,
    const char *toast)
{
    adv_display_clear(COL_BG);
    draw_topbar(st, page);

    switch (page % 7) {
        case 0: draw_sentinel(st); break;
        case 1: draw_spectrum(st); break;
        case 2: draw_skyplot(st); break;
        case 3: draw_sentry(st); break;
        case 4: draw_foxhunt(st, fox_cursor); break;
        case 5: draw_drones_shadow(st); break;
        default: draw_control(st, ctrl_cursor); break;
    }

    draw_bottombar(page, toast);
    adv_display_flush();
}
