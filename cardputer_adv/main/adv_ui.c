#include "adv_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "adv_c6_link.h"
#include "adv_display.h"

/* High-Contrast Dark Tactical Palette tuned for 1.14" ST7789V2 IPS */
#define COL_BG       adv_rgb(6, 10, 18)
#define COL_PANEL    adv_rgb(16, 26, 44)
#define COL_PANEL_HI adv_rgb(28, 48, 82)
#define COL_BAR_BG   adv_rgb(12, 20, 36)
#define COL_BORDER   adv_rgb(48, 72, 112)
#define COL_TEXT     adv_rgb(248, 252, 255)
#define COL_MUTED    adv_rgb(172, 194, 224)
#define COL_CYAN     adv_rgb(64, 204, 255)
#define COL_EMERALD  adv_rgb(22, 214, 148)
#define COL_AMBER    adv_rgb(255, 178, 24)
#define COL_ORANGE   adv_rgb(255, 128, 32)
#define COL_RED      adv_rgb(255, 76, 76)
#define COL_PURPLE   adv_rgb(184, 156, 255)
#define COL_WHITE    adv_rgb(255, 255, 255)
#define COL_DIM_BAR  adv_rgb(26, 40, 62)
#define COL_FILL_C   adv_rgb(18, 54, 84)
#define COL_FILL_R   adv_rgb(72, 24, 34)

static const char *s_lvl_names[4] = {"NOMINAL", "ADVISORY", "WARNING", "CRITICAL"};
static const char *s_page_short[7] = {"1/7 SENT", "2/7 SPEC", "3/7 SKY", "4/7 CSI", "5/7 FOX", "6/7 DRN", "7/7 CTRL"};
static const char *s_page_hints[7] = {
    "1-7:Pg ,/:Nav S:Sim Z:Zone U:UART",
    "1-7:Pg ,/:Nav S:Sim R:Reset",
    "1-7:Pg ,/:Nav Ent/Z:SaveZone S:Sim",
    "Ent:Arm/Dis R:Recal C:Clr ,/:Nav",
    ";/.:Sel Ent:Lock M:Mute X:Stop",
    "1-7:Pg ,/:Nav S:DroneSim U:UART",
    ";/.:Move Ent:Toggle/Run ,/:Nav",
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

/* ── Boot Splash Screen (Animated Tactical Radar + Shield Emblem) ──────────── */
void adv_ui_splash(int frame, int total_frames)
{
    adv_display_clear(COL_BG);
    adv_display_rrect(2, 2, ADV_LCD_W - 4, ADV_LCD_H - 4, COL_BORDER);

    /* Left animated radar scope */
    const int cx = 52, cy = 62, R = 38;
    adv_display_fill_circle(cx, cy, R, COL_PANEL);
    adv_display_circle(cx, cy, R, COL_CYAN);
    adv_display_circle(cx, cy, 26, COL_BORDER);
    adv_display_circle(cx, cy, 14, COL_DIM_BAR);
    adv_display_hline(cx - R, cy, R * 2, COL_DIM_BAR);
    adv_display_vline(cx, cy - R, R * 2, COL_DIM_BAR);

    /* Rotating radar sweep arm + trail */
    float deg = -75.0f + (float)frame * (360.0f / (float)(total_frames > 0 ? total_frames : 24));
    for (int t = 3; t >= 0; t--) {
        float a = (deg - (float)(t * 8)) * 0.01745329f;
        int ex = cx + (int)((float)(R - 1) * cosf(a));
        int ey = cy + (int)((float)(R - 1) * sinf(a));
        uint16_t scol = (t == 0) ? COL_WHITE : (t == 1 ? COL_CYAN : COL_FILL_C);
        adv_display_line(cx, cy, ex, ey, scol);
    }

    /* Center tactical shield crest with emerald visor + RF pulse */
    adv_display_fill_rrect(cx - 14, cy - 13, 29, 25, COL_BG);
    adv_display_rrect(cx - 14, cy - 13, 29, 25, COL_CYAN);
    /* Emerald visor eyes */
    adv_display_fill_rect(cx - 9, cy - 6, 6, 4, COL_EMERALD);
    adv_display_fill_rect(cx + 4, cy - 6, 6, 4, COL_EMERALD);
    /* Cyan RF pulse wave */
    adv_display_hline(cx - 10, cy + 5, 5, COL_CYAN);
    adv_display_line(cx - 5, cy + 5, cx - 2, cy + 1, COL_CYAN);
    adv_display_line(cx - 2, cy + 1, cx + 1, cy + 8, COL_CYAN);
    adv_display_line(cx + 1, cy + 8, cx + 4, cy + 2, COL_CYAN);
    adv_display_line(cx + 4, cy + 2, cx + 6, cy + 5, COL_CYAN);
    adv_display_hline(cx + 6, cy + 5, 5, COL_CYAN);

    /* Radar blips */
    if (frame >= 3)  adv_display_fill_circle(cx + 22, cy - 20, 3, COL_EMERALD);
    if (frame >= 8)  adv_display_fill_circle(cx - 24, cy - 12, 3, COL_AMBER);
    if (frame >= 13) adv_display_fill_circle(cx + 23, cy + 18, 3, COL_RED);

    /* Right wordmark & tactical subtitle */
    adv_display_text_bold(102, 22, "GHOST", COL_CYAN, 2);
    adv_display_text_bold(102, 41, "WATCH", COL_WHITE, 2);
    adv_display_pill_bold(102, 62, "v3.0", COL_BG, COL_EMERALD, 4, 12);
    adv_display_text_bold(140, 64, "SENTINEL", COL_AMBER, 1);

    adv_display_text_bold(102, 81, "RF / GNSS SHIELD", COL_TEXT, 1);
    adv_display_text(102, 93, "CARDPUTER-ADV", COL_MUTED, 1);

    /* Animated boot progress bar */
    const int bx = 14, by = 113, bw = 212, bh = 8;
    adv_display_fill_rrect(bx, by, bw, bh, COL_PANEL);
    adv_display_rrect(bx, by, bw, bh, COL_BORDER);
    int pct = ((frame + 1) * 100) / (total_frames > 0 ? total_frames : 1);
    if (pct > 100) pct = 100;
    int fw = ((bw - 4) * pct) / 100;
    if (fw > 2) adv_display_fill_rrect(bx + 2, by + 2, fw, bh - 4, COL_CYAN);

    adv_display_flush();
}

static void draw_topbar(const gw_state_t *st, int page)
{
    adv_display_fill_rect(0, 0, ADV_LCD_W, 14, COL_BAR_BG);
    adv_display_hline(0, 14, ADV_LCD_W, COL_BORDER);
    adv_display_text_bold(3, 3, "GW", COL_CYAN, 1);

    int x = 20;
    if (st->c6_connected) {
        x += adv_display_pill_bold(x, 1, "C6 BOARD", COL_BG, COL_EMERALD, 3, 12) + 3;
    } else {
        x += adv_display_pill_bold(x, 1, "STDALONE", COL_BG, COL_CYAN, 3, 12) + 3;
    }

    char badge[24];
    if (st->zone_conflict && st->zone_name[0]) {
        snprintf(badge, sizeof(badge), "ZN:%.5s!", st->zone_name);
        adv_display_pill_bold(x, 1, badge, COL_WHITE, COL_RED, 3, 12);
    } else if (strcmp(st->sim_mode, "off") != 0) {
        snprintf(badge, sizeof(badge), "SIM:%.4s", st->sim_mode);
        adv_display_pill_bold(x, 1, badge, COL_BG, COL_AMBER, 3, 12);
    } else if (st->zone_name[0]) {
        snprintf(badge, sizeof(badge), "ZN:%.4s %u%%", st->zone_name, st->zone_pct);
        adv_display_pill_bold(x, 1, badge, COL_BG, COL_EMERALD, 3, 12);
    }

    const char *pt = s_page_short[page % 7];
    int tw = adv_display_text_w(pt, 1);
    adv_display_text(ADV_LCD_W - tw - 3, 3, pt, COL_TEXT, 1);
}

static void draw_bottombar(int page, const char *toast)
{
    adv_display_fill_rect(0, 123, ADV_LCD_W, 12, COL_BAR_BG);
    adv_display_hline(0, 123, ADV_LCD_W, COL_BORDER);
    char buf[42];
    if (toast && toast[0]) {
        clip_copy(buf, sizeof(buf), toast, 34);
        adv_display_text_bold(4, 126, buf, COL_AMBER, 1);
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
    adv_display_fill_rrect(3, 17, 234, 37, COL_PANEL);
    adv_display_rrect(3, 17, 234, 37, lvl >= 2 ? col : COL_BORDER);
    adv_display_pill_bold(7, 21, s_lvl_names[lvl], lvl == 3 ? COL_WHITE : COL_BG, col, 4, 14);

    char buf[32];
    snprintf(buf, sizeof(buf), "%u%%", st->score);
    adv_display_text_bold(73, 20, buf, col, 2);

    snprintf(buf, sizeof(buf), "SV:%2u S:%4.1f", st->sats, st->snr_mean);
    adv_display_text_bold(138, 21, buf, COL_TEXT, 1);
    snprintf(buf, sizeof(buf), "W:%2u B:%2u J:%u%%", st->wifi_cnt, st->ble_cnt, st->jacc_pct);
    adv_display_text(138, 32, buf, st->cam_suspects ? COL_RED : COL_MUTED, 1);

    /* Threat bar */
    adv_display_fill_rrect(7, 45, 226, 6, COL_BG);
    int fw = (226 * (st->score > 100 ? 100 : st->score)) / 100;
    if (fw > 2) adv_display_fill_rrect(7, 45, fw, 6, col);

    /* 6-Sensor Mini Cards */
    static const char *lbls[6] = {"RF", "KIN", "SNR", "CLK", "CON", "JAM"};
    uint8_t vals[6] = {st->s_rf, st->s_kin, st->s_snr, st->s_clk, st->s_con, st->s_jam};
    for (int i = 0; i < 6; i++) {
        int x0 = 3 + i * 39;
        uint8_t v = vals[i] > 100 ? 100 : vals[i];
        uint16_t vc = v >= 70 ? COL_RED : (v >= 35 ? COL_AMBER : COL_EMERALD);
        adv_display_fill_rrect(x0, 57, 37, 44, COL_PANEL);
        adv_display_rrect(x0, 57, 37, 44, v >= 45 ? vc : COL_BORDER);
        adv_display_text_bold(x0 + 4, 60, lbls[i], COL_TEXT, 1);
        adv_display_fill_rect(x0 + 5, 70, 27, 19, COL_BG);
        int gh = (19 * v) / 100;
        if (gh > 0) adv_display_fill_rect(x0 + 5, 89 - gh, 27, gh, vc);
        snprintf(buf, sizeof(buf), "%u", v);
        int tw = adv_display_text_w(buf, 1);
        adv_display_text_bold(x0 + (37 - tw) / 2 - 1, 91, buf, v > 0 ? vc : COL_TEXT, 1);
    }

    /* Summary strip */
    adv_display_fill_rrect(3, 104, 234, 17, COL_PANEL);
    adv_display_rrect(3, 104, 234, 17, COL_BORDER);
    adv_display_fill_circle(11, 112, 3, col);
    char sum[38];
    clip_copy(sum, sizeof(sum), st->summary, 31);
    adv_display_text_bold(19, 109, sum, COL_TEXT, 1);
}

/* ── Page 1: 2.4G SPECTRUM ─────────────────────────────────────────────────── */
static void draw_spectrum(const gw_state_t *st)
{
    adv_display_text_bold(4, 17, "2.4G SPEC (11-26)", COL_WHITE, 1);
    char buf[32];
    snprintf(buf, sizeof(buf), "PK:%d d:%+.1f", (int)st->ed_peak_dbm, st->ed_delta_db);
    uint16_t dcol = st->ed_delta_db >= 14.0f ? COL_RED : (st->ed_delta_db >= 8.0f ? COL_AMBER : COL_CYAN);
    int tw = adv_display_text_w(buf, 1);
    adv_display_text_bold(ADV_LCD_W - tw - 12, 17, buf, dcol, 1);

    /* Chart panel */
    adv_display_fill_rrect(3, 27, 234, 76, COL_PANEL);
    adv_display_rrect(3, 27, 234, 76, COL_BORDER);

    const int py0 = 32, py1 = 91;
    static const int grid_db[3] = {-90, -60, -30};
    for (int g = 0; g < 3; g++) {
        float frac = (float)(grid_db[g] + 96) / 76.0f;
        int yy = py1 - (int)(frac * (py1 - py0));
        adv_display_hline(26, yy, 207, COL_DIM_BAR);
        snprintf(buf, sizeof(buf), "%d", grid_db[g]);
        adv_display_text(5, yy - 3, buf, COL_MUTED, 1);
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
            adv_display_text_bold(x0, py1 + 2, buf, COL_TEXT, 1);
        }
    }

    /* Footer pills */
    int x = 3;
    snprintf(buf, sizeof(buf), "W:%u", st->wifi_cnt);
    x += adv_display_pill_bold(x, 106, buf, COL_CYAN, COL_PANEL, 4, 14) + 4;
    snprintf(buf, sizeof(buf), "B:%u", st->ble_cnt);
    x += adv_display_pill_bold(x, 106, buf, COL_PURPLE, COL_PANEL, 4, 14) + 4;
    snprintf(buf, sizeof(buf), "15.4:%u", st->i154_cnt);
    x += adv_display_pill_bold(x, 106, buf, COL_EMERALD, COL_PANEL, 4, 14) + 4;
    snprintf(buf, sizeof(buf), "JAM:%u%%", st->s_jam);
    uint16_t jcol = st->s_jam >= 60 ? COL_RED : (st->s_jam >= 30 ? COL_AMBER : COL_EMERALD);
    adv_display_pill_bold(x, 106, buf, jcol, COL_PANEL, 4, 14);
}

/* ── Page 2: SKYPLOT & RF ZONE ─────────────────────────────────────────────── */
static void draw_skyplot(const gw_state_t *st)
{
    /* Polar radar left */
    adv_display_fill_rrect(3, 17, 105, 104, COL_PANEL);
    adv_display_rrect(3, 17, 105, 104, COL_BORDER);
    const int cx = 55, cy = 69, R = 40;
    adv_display_circle(cx, cy, R, COL_CYAN);
    adv_display_circle(cx, cy, (R * 2) / 3, COL_BORDER);
    adv_display_circle(cx, cy, R / 3, COL_DIM_BAR);
    adv_display_hline(cx - R, cy, R * 2, COL_DIM_BAR);
    adv_display_vline(cx, cy - R, R * 2, COL_DIM_BAR);
    adv_display_text_bold(cx - 3, cy - R - 9, "N", COL_CYAN, 1);
    adv_display_text_bold(cx - 3, cy + R + 2, "S", COL_TEXT, 1);
    adv_display_text_bold(cx + R + 3, cy - 3, "E", COL_TEXT, 1);
    adv_display_text_bold(cx - R - 9, cy - 3, "W", COL_TEXT, 1);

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
        int dr = sat->snr >= 35 ? 4 : 3;
        adv_display_fill_circle(sx, sy, dr, scol);
        if (sat->snr >= 28) {
            snprintf(buf, sizeof(buf), "%u", sat->prn);
            adv_display_text_bold(sx + 5, sy - 3, buf, COL_WHITE, 1);
        }
    }
    if (st->sky_cnt == 0) {
        adv_display_text_bold(26, 65, "NO SATS", COL_MUTED, 1);
    }

    /* Right Top: GNSS Fix */
    adv_display_fill_rrect(112, 17, 125, 51, COL_PANEL);
    adv_display_rrect(112, 17, 125, 51, COL_BORDER);
    if (strcmp(st->sim_mode, "off") != 0) {
        snprintf(buf, sizeof(buf), "SIM:%.4s", st->sim_mode);
        adv_display_pill_bold(116, 20, buf, COL_BG, COL_AMBER, 3, 12);
    } else if (st->has_fix) {
        adv_display_pill_bold(116, 20, "3D FIX", COL_BG, COL_EMERALD, 3, 12);
    } else {
        adv_display_pill_bold(116, 20, "NO FIX", COL_WHITE, COL_BORDER, 3, 12);
    }
    snprintf(buf, sizeof(buf), "SV:%2u", st->sats);
    adv_display_text_bold(196, 22, buf, COL_CYAN, 1);

    if (st->has_fix && (st->lat != 0.0 || st->lon != 0.0)) {
        snprintf(buf, sizeof(buf), "LA:%9.5f", st->lat);
        adv_display_text_bold(116, 36, buf, COL_WHITE, 1);
        snprintf(buf, sizeof(buf), "LO:%9.5f", st->lon);
        adv_display_text_bold(116, 46, buf, COL_WHITE, 1);
        snprintf(buf, sizeof(buf), "SNR:%4.1f SD:%3.1f", st->snr_mean, st->snr_sd);
        adv_display_text(116, 57, buf, COL_MUTED, 1);
    } else {
        adv_display_text_bold(116, 37, st->c6_connected ? "C6 Acquiring" : "Attach C6 Bd", COL_TEXT, 1);
        adv_display_text(116, 48, "or press S: Sim", COL_MUTED, 1);
        snprintf(buf, sizeof(buf), "SNR:%4.1f J:%u%%", st->snr_mean, st->jacc_pct);
        adv_display_text_bold(116, 58, buf, COL_CYAN, 1);
    }

    /* Right Bottom: RF Zone */
    adv_display_fill_rrect(112, 71, 125, 50, COL_PANEL);
    adv_display_rrect(112, 71, 125, 50, st->zone_conflict ? COL_RED : COL_BORDER);
    adv_display_text_bold(116, 75, "RF ZONE", COL_CYAN, 1);
    if (st->zone_conflict) {
        snprintf(buf, sizeof(buf), "SPOOF %.5s!", st->zone_name);
        adv_display_pill_bold(116, 85, buf, COL_WHITE, COL_RED, 3, 12);
    } else if (st->zone_name[0]) {
        snprintf(buf, sizeof(buf), "%.6s %u%%", st->zone_name, st->zone_pct);
        adv_display_pill_bold(116, 85, buf, COL_BG, COL_EMERALD, 3, 12);
    } else {
        adv_display_text_bold(116, 87, "Unmapped", COL_MUTED, 1);
    }
    snprintf(buf, sizeof(buf), "Saved: %u/8", st->zone_saved_cnt);
    adv_display_text_bold(116, 100, buf, COL_WHITE, 1);
    adv_display_text_bold(116, 110, "G", COL_CYAN, 1);
    adv_display_text_bold(134, 110, "R", COL_AMBER, 1);
    adv_display_text_bold(152, 110, "E", COL_EMERALD, 1);
    adv_display_text_bold(170, 110, "B", COL_PURPLE, 1);
}

/* ── Page 3: CSI SENTRY ────────────────────────────────────────────────────── */
static void draw_sentry(const gw_state_t *st)
{
    char lbl[16];
    uint16_t fg = COL_WHITE, bg = COL_BORDER;
    if (st->sentry_state == 11) {
        snprintf(lbl, sizeof(lbl), "BREACH!"); fg = COL_WHITE; bg = COL_RED;
    } else if (st->sentry_state == 10) {
        snprintf(lbl, sizeof(lbl), "ARMED"); fg = COL_BG; bg = COL_EMERALD;
    } else if (st->sentry_state >= 1 && st->sentry_state <= 5) {
        snprintf(lbl, sizeof(lbl), "ARM %us", st->sentry_state); fg = COL_BG; bg = COL_AMBER;
    } else {
        snprintf(lbl, sizeof(lbl), "DISARMED"); fg = COL_WHITE; bg = COL_BORDER;
    }
    adv_display_pill_bold(3, 17, lbl, fg, bg, 4, 15);

    char buf[32];
    snprintf(buf, sizeof(buf), "%u%%", st->csi_mot);
    adv_display_text_bold(76, 18, buf, st->csi_mot >= st->csi_thresh ? COL_RED : COL_CYAN, 2);
    snprintf(buf, sizeof(buf), "THR:%u%%", st->csi_thresh);
    adv_display_text_bold(134, 18, buf, COL_AMBER, 1);
    snprintf(buf, sizeof(buf), "BR:%u", st->breach_cnt);
    adv_display_text_bold(192, 18, buf, st->breach_cnt ? COL_RED : COL_MUTED, 1);

    /* Sparkline graph */
    const int gx0 = 3, gy0 = 35, gw = 234, gh = 66;
    adv_display_fill_rrect(gx0, gy0, gw, gh, COL_PANEL);
    adv_display_rrect(gx0, gy0, gw, gh, st->sentry_state == 11 ? COL_RED : COL_BORDER);

    const char *mtag = st->c6_connected ? "WiFi6-CSI" : "AP-RSSI";
    adv_display_text_bold(gx0 + gw - adv_display_text_w(mtag, 1) - 12, gy0 + 4, mtag, COL_MUTED, 1);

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
            if (i > 0) {
                adv_display_line(prev_x, prev_y, px, py, lcol);
                adv_display_line(prev_x, prev_y - 1, px, py - 1, lcol);
            }
            prev_x = px; prev_y = py;
        }
    }

    /* Bottom breach log */
    adv_display_fill_rrect(3, 104, 234, 17, COL_PANEL);
    adv_display_rrect(3, 104, 234, 17, COL_BORDER);
    if (st->breach_log_cnt > 0) {
        const gw_breach_t *b = &st->breach_log[st->breach_log_cnt - 1];
        snprintf(buf, sizeof(buf), "Breach: T+%lus (%u%%)", (unsigned long)b->uptime_s, b->peak);
        adv_display_text_bold(9, 109, buf, COL_RED, 1);
    } else if (st->sentry_state == 10) {
        adv_display_text_bold(9, 109, "Perimeter armed & quiet", COL_EMERALD, 1);
    } else {
        adv_display_text_bold(9, 109, "Enter: ARM 5s tripwire", COL_TEXT, 1);
    }
}

/* ── Page 4: FOXHUNT & CAMERA DETECTOR ─────────────────────────────────────── */
static void draw_foxhunt(const gw_state_t *st, int cursor)
{
    adv_display_fill_rrect(3, 17, 234, 44, COL_PANEL);
    adv_display_rrect(3, 17, 234, 44, st->fox_active ? COL_CYAN : COL_BORDER);
    adv_display_pill_bold(204, 20, st->geiger_audio ? "SND" : "MUT",
                          st->geiger_audio ? COL_BG : COL_WHITE,
                          st->geiger_audio ? COL_EMERALD : COL_MUTED, 3, 12);

    char buf[44];
    if (st->fox_active) {
        char lbl[14];
        clip_copy(lbl, sizeof(lbl), st->fox_label[0] ? st->fox_label : "TARGET", 11);
        snprintf(buf, sizeof(buf), "LOCK: %s", lbl);
        adv_display_text_bold(8, 21, buf, COL_CYAN, 1);
        uint16_t rcol = st->fox_rssi >= -50 ? COL_RED : (st->fox_rssi >= -68 ? COL_AMBER : COL_EMERALD);
        snprintf(buf, sizeof(buf), "%ddB", (int)st->fox_rssi);
        adv_display_text_bold(8, 32, buf, rcol, 2);
        snprintf(buf, sizeof(buf), "PK:%d  PPS:%u", (int)st->fox_peak, st->fox_pps);
        adv_display_text_bold(96, 36, buf, COL_WHITE, 1);

        /* 20 crisp LED Geiger segments */
        adv_display_fill_rrect(7, 49, 226, 9, COL_BG);
        int clamped = st->fox_rssi < -95 ? -95 : (st->fox_rssi > -30 ? -30 : st->fox_rssi);
        int lit = ((clamped + 95) * 20) / 65;
        for (int s = 0; s < 20; s++) {
            uint16_t sc = (s < lit) ? (s < 8 ? COL_EMERALD : (s < 14 ? COL_AMBER : COL_RED)) : COL_DIM_BAR;
            adv_display_fill_rect(10 + s * 11, 51, 9, 5, sc);
        }
        int pkc = st->fox_peak < -95 ? -95 : (st->fox_peak > -30 ? -30 : st->fox_peak);
        int px = 10 + ((pkc + 95) * 218) / 65;
        adv_display_vline(px, 48, 11, COL_WHITE);
    } else {
        adv_display_text_bold(8, 22, "FOXHUNT - Select + Enter", COL_WHITE, 1);
        snprintf(buf, sizeof(buf), "Cams:%u   Top Score:%u%%", st->cam_suspects, st->top_cam_score);
        adv_display_text_bold(8, 35, buf, st->cam_suspects ? COL_AMBER : COL_MUTED, 1);
        adv_display_fill_rrect(7, 49, 226, 9, COL_BG);
    }

    /* Spacious 3-row Emitter list (18px per row — much easier to read!) */
    adv_display_fill_rrect(3, 64, 234, 57, COL_PANEL);
    adv_display_rrect(3, 64, 234, 57, COL_BORDER);
    if (st->emitter_cnt == 0) {
        adv_display_text_bold(18, 88, "Scanning 2.4G Wi-Fi...", COL_MUTED, 1);
        return;
    }

    int n = st->emitter_cnt;
    if (cursor < 0) cursor = 0;
    if (cursor >= n) cursor = n - 1;
    int start = cursor - 1;
    if (start > n - 3) start = n - 3;
    if (start < 0) start = 0;

    for (int r = 0; r < 3 && (start + r) < n; r++) {
        int idx = start + r;
        const gw_emitter_t *em = &st->emitters[idx];
        int ry = 67 + r * 17;
        bool sel = (idx == cursor);
        if (sel) {
            adv_display_fill_rrect(6, ry, 228, 16, COL_PANEL_HI);
            adv_display_rrect(6, ry, 228, 16, COL_CYAN);
        }
        adv_display_pill_bold(9, ry + 2, em->proto == 0 ? "W" : "B", COL_BG,
                              em->proto == 0 ? COL_CYAN : COL_PURPLE, 2, 12);
        char nm[14];
        clip_copy(nm, sizeof(nm), em->label, 11);
        adv_display_text_bold(26, ry + 5, nm, sel ? COL_WHITE : COL_TEXT, 1);
        if (em->cam_score >= 35) {
            snprintf(buf, sizeof(buf), "CAM%u", em->cam_score);
            adv_display_pill_bold(114, ry + 2, buf, em->cam_score >= 55 ? COL_WHITE : COL_BG,
                                  em->cam_score >= 55 ? COL_RED : COL_AMBER, 3, 12);
        } else {
            snprintf(buf, sizeof(buf), "CH%02u", em->channel);
            adv_display_text(124, ry + 5, buf, COL_MUTED, 1);
        }
        uint16_t rc = em->rssi >= -60 ? COL_EMERALD : (em->rssi >= -78 ? COL_AMBER : COL_MUTED);
        snprintf(buf, sizeof(buf), "%4ddB", (int)em->rssi);
        adv_display_text_bold(186, ry + 5, buf, rc, 1);
    }
}

/* ── Page 5: DRONES & C6 LINK ──────────────────────────────────────────────── */
static void draw_drones_shadow(const gw_state_t *st)
{
    char buf[40];
    adv_display_fill_rrect(3, 17, 234, 50, COL_PANEL);
    adv_display_rrect(3, 17, 234, 50, st->drone_cnt ? COL_ORANGE : COL_BORDER);
    snprintf(buf, sizeof(buf), "DRONE REMOTE ID (%u)", st->drone_cnt);
    adv_display_text_bold(9, 21, buf, st->drone_cnt ? COL_ORANGE : COL_CYAN, 1);
    if (st->drone_cnt > 0 && st->drone_top.uas_id[0]) {
        adv_display_text_bold(9, 36, st->drone_top.uas_id, COL_WHITE, 1);
        snprintf(buf, sizeof(buf), "D:%dm AGL:%dm %ddB",
                 (int)st->drone_top.dist_m, (int)st->drone_top.agl_m, (int)st->drone_top.rssi);
        adv_display_text_bold(9, 50, buf, COL_AMBER, 1);
    } else {
        adv_display_text_bold(9, 36, "No Drone RID beacons", COL_MUTED, 1);
        adv_display_text(9, 50, "Press S (Drone Sim) or C6 Bd", COL_MUTED, 1);
    }

    adv_display_fill_rrect(3, 70, 234, 51, COL_PANEL);
    adv_display_rrect(3, 70, 234, 51, st->shadow_cnt ? COL_RED : COL_BORDER);
    snprintf(buf, sizeof(buf), "SHADOW (%u) | C6 LINK", st->shadow_cnt);
    adv_display_text_bold(9, 74, buf, COL_PURPLE, 1);
    snprintf(buf, sizeof(buf), "UART: %s (%s)",
             adv_c6_uart_name(st->uart_preset), adv_c6_uart_name(st->uart_active));
    adv_display_text_bold(9, 89, buf, COL_WHITE, 1);
    adv_display_text_bold(9, 104,
                          st->c6_connected ? "C6 BOARD LINKED @ 115200" : "Probing EXT/Grove (U=set)",
                          st->c6_connected ? COL_EMERALD : COL_AMBER, 1);
}

/* ── Page 6: CONTROL (5 Spacious Bold Rows) ────────────────────────────────── */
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

    adv_display_fill_rrect(3, 17, 234, 104, COL_PANEL);
    adv_display_rrect(3, 17, 234, 104, COL_BORDER);

    if (cursor < 0) cursor = 0;
    if (cursor >= ADV_CTRL_COUNT) cursor = ADV_CTRL_COUNT - 1;
    int start = cursor - 2;
    if (start > ADV_CTRL_COUNT - 5) start = ADV_CTRL_COUNT - 5;
    if (start < 0) start = 0;

    char val[24];
    for (int r = 0; r < 5; r++) {
        int idx = start + r;
        int ry = 21 + r * 19;
        bool sel = (idx == cursor);
        if (sel) {
            adv_display_fill_rrect(7, ry, 226, 18, COL_PANEL_HI);
            adv_display_rrect(7, ry, 226, 18, COL_CYAN);
        }
        adv_display_text_bold(12, ry + 5, names[idx], sel ? COL_WHITE : COL_TEXT, 1);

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
        int tw = (int)strlen(val) * 7;
        adv_display_text_bold(228 - tw, ry + 5, val, vc, 1);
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
