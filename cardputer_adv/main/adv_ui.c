#include "adv_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "adv_c6_link.h"
#include "adv_display.h"
#include "adv_opsec.h"
#include "adv_splash_art.h"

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
    "1-7:Pg ,/:Nav S:Sim Z:Zone P:Priv",
    "1-7:Pg ,/:Nav S:Sim R:Reset P:Priv",
    "1-7:Pg ,/:Nav Ent/Z:SaveZone P:Priv",
    "Ent:Arm V:Scope/Vit R:Cal C:Clr",
    ";/.:Sel Ent:Hunt W:Wtch I:Ign X:Stp",
    "1-7:Pg ,/:Nav S:DroneSim U:UART",
    ";/.:Move Ent:Toggle/Run P:Priv",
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

/* Fast deterministic PRNG for crisp cyberpunk glitch slices & snow */
static uint32_t s_rng = 0x51A5C0DEu;
static inline uint32_t glitch_rand(void)
{
    uint32_t x = s_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_rng = x;
    return x;
}

static inline uint16_t bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

/* Blit 104x104 RGB565 sprite (with optional morph partner, slice tear, RGB chromatic split & scanlines) */
static void blit_glitch_sprite(
    const uint16_t *spr_a,
    const uint16_t *spr_b,
    int mix_b_pct,      /* 0 = 100% A, 100 = 100% B */
    int ox,
    int oy,
    int tear_amp,       /* max horizontal slice tear in px */
    int chroma_px,      /* RGB channel split in px */
    bool scanlines)
{
    const int S = ADV_SPR_SIZE;
    int band_y = 0;
    int band_h = 4;
    int band_dx = 0;
    const uint16_t *band_src = spr_a;

    for (int y = 0; y < S; y++) {
        if (y >= band_y) {
            band_h = 2 + (int)(glitch_rand() % 7);
            band_y = y + band_h;
            if (tear_amp > 0 && (glitch_rand() % 100) < 58) {
                band_dx = (int)(glitch_rand() % (uint32_t)(tear_amp * 2 + 1)) - tear_amp;
            } else {
                band_dx = 0;
            }
            if (spr_b && mix_b_pct > 0) {
                band_src = ((int)(glitch_rand() % 100) < mix_b_pct) ? spr_b : spr_a;
            } else {
                band_src = spr_a;
            }
        }

        int dy = oy + y;
        if (dy < 0 || dy >= ADV_LCD_H) continue;
        bool dim_line = scanlines && ((dy & 1) == 1);
        const uint16_t *row = &band_src[y * S];

        for (int x = 0; x < S; x++) {
            int dx = ox + x + band_dx;
            if (dx < 0 || dx >= ADV_LCD_W) continue;

            uint16_t c;
            if (chroma_px > 0) {
                int xr = x - chroma_px;
                int xb = x + chroma_px;
                uint16_t cr = (xr >= 0 && xr < S) ? row[xr] : 0;
                uint16_t cg = row[x];
                uint16_t cb = (xb >= 0 && xb < S) ? row[xb] : 0;
                c = (uint16_t)((cr & 0xF800u) | (cg & 0x07E0u) | (cb & 0x001Fu));
            } else {
                c = row[x];
            }

            if (dim_line) {
                /* Subtle CRT scanline darkening (~75% brightness) */
                uint16_t r = (uint16_t)(((c >> 11) * 3u) >> 2);
                uint16_t g = (uint16_t)((((c >> 5) & 0x3Fu) * 3u) >> 2);
                uint16_t b = (uint16_t)(((c & 0x1Fu) * 3u) >> 2);
                c = (uint16_t)((r << 11) | (g << 5) | b);
            }
            adv_display_pixel(dx, dy, bswap16(c));
        }
    }
}

/* Glitch-decode text: reveals characters left-to-right with cyberpunk scramble */
static void draw_glitch_word(int x, int y, const char *target, int reveal_chars, uint16_t col, int scale)
{
    static const char glyph[] = "#$%@01X7*+";
    char buf[16];
    int n = (int)strlen(target);
    if (n > 15) n = 15;
    for (int i = 0; i < n; i++) {
        if (i < reveal_chars) {
            buf[i] = target[i];
        } else if (i == reveal_chars) {
            buf[i] = glyph[glitch_rand() % (sizeof(glyph) - 1)];
        } else {
            buf[i] = ' ';
        }
    }
    buf[n] = '\0';
    adv_display_text_bold(x, y, buf, col, scale);
}

/* ── Cyberpunk Glitch Boot Splash: Rabbit-Labs -> Anubis -> GhostWatch ─────── */
void adv_ui_splash(int frame, int total_frames)
{
    s_rng = 0x9E3779B9u ^ (uint32_t)(frame * 2654435761u);
    adv_display_clear(COL_BG);

    /* Subtle CRT border & ambient glitch scanbars */
    adv_display_rrect(1, 1, ADV_LCD_W - 2, ADV_LCD_H - 2, COL_DIM_BAR);

    const int cx = (ADV_LCD_W - ADV_SPR_SIZE) / 2; /* 68 */

    if (frame < 18) {
        /* Beat 1: CRT snap-on -> Rabbit-Labs mark */
        int chroma = (frame < 6) ? (7 - frame) : ((frame == 15) ? 3 : 0);
        int tear   = (frame < 5) ? (12 - frame * 2) : ((frame == 15) ? 5 : 0);
        blit_glitch_sprite(s_spr_rabbit, NULL, 0, cx, 8, tear, chroma, frame < 14);
        if (frame >= 4) {
            adv_display_text_bold(64, 117, "RABBIT-LABS", COL_CYAN, 1);
        }
    } else if (frame < 36) {
        /* Beat 2: Frantic Glitch Morph (Rabbit-Labs <-> Anubis Darkwatch) */
        int p = ((frame - 18) * 100) / 18; /* 0..100 */
        int amp = (p < 50) ? (4 + p / 4) : (4 + (100 - p) / 4);
        int chroma = 4 + (int)(glitch_rand() % 5);
        blit_glitch_sprite(s_spr_rabbit, s_spr_anubis, p, cx, 8, amp, chroma, true);
        /* Horizontal neon glitch bars */
        for (int b = 0; b < 5; b++) {
            int gy = 10 + (int)(glitch_rand() % 108);
            int gw = 24 + (int)(glitch_rand() % 110);
            int gx = (int)(glitch_rand() % (uint32_t)(ADV_LCD_W - gw));
            uint16_t gc = (b & 1) ? COL_RED : COL_CYAN;
            adv_display_hline(gx, gy, gw, gc);
        }
        adv_display_text_bold(56, 117, (frame & 1) ? "// SIGNAL MORPH" : "// SYNCING RF..", COL_RED, 1);
    } else if (frame < 48) {
        /* Beat 3: Clean lock onto Anubis Darkwatch logo, then micro-jitter */
        int jitter = (frame >= 45) ? (frame - 44) * 3 : 0;
        int chroma = (frame == 36) ? 3 : ((frame >= 45) ? 4 : 0);
        blit_glitch_sprite(s_spr_anubis, NULL, 0, cx, 8, jitter, chroma, frame >= 45);
        adv_display_text_bold(52, 117, "ANUBIS DARKWATCH", COL_RED, 1);
    } else if (frame < 64) {
        /* Beat 4: Glitch Tear Anubis -> GhostWatch Phantom & slide left */
        int k = frame - 48; /* 0..15 */
        int p = (k * 100) / 15;
        int ox = cx - ((cx - 10) * k) / 15; /* smoothly slides 68 -> 10 */
        const uint16_t *src_a = (k == 5 || k == 10) ? s_spr_rabbit : s_spr_anubis;
        int tear = 14 - (k / 2);
        int chroma = (k < 13) ? (5 - k / 4) : 2;
        blit_glitch_sprite(src_a, s_spr_ghost, p, ox, 10, tear, chroma, true);
        for (int b = 0; b < 6; b++) {
            int gy = 8 + (int)(glitch_rand() % 112);
            int gw = 20 + (int)(glitch_rand() % 90);
            int gx = (int)(glitch_rand() % (uint32_t)(ADV_LCD_W - gw));
            uint16_t gc = (b % 3 == 0) ? COL_EMERALD : ((b % 3 == 1) ? COL_CYAN : COL_RED);
            adv_display_hline(gx, gy, gw, gc);
        }
    } else {
        /* Beat 5: Clean GhostWatch Phantom lock + ethereal float + glitch-decode title (~2.75s hold) */
        int k = frame - 64; /* 0..80 */
        int bob = (int)lroundf(sinf((float)k * 0.22f) * 2.5f);
        int micro_glitch = (k == 1 || k == 24 || k == 54) ? 2 : 0;
        blit_glitch_sprite(s_spr_ghost, NULL, 0, 10, 11 + bob, micro_glitch, micro_glitch, false);

        int rev1 = (k / 2) + 1;
        int rev2 = (k >= 6) ? ((k - 6) / 2) + 1 : 0;
        draw_glitch_word(122, 20, "GHOST", rev1, COL_CYAN, 2);
        draw_glitch_word(122, 40, "WATCH", rev2, COL_WHITE, 2);

        if (k >= 10) {
            adv_display_pill_bold(122, 63, "v3.0", COL_BG, COL_EMERALD, 4, 12);
            adv_display_text_bold(160, 65, "SENTINEL", COL_AMBER, 1);
        }
        if (k >= 14) {
            adv_display_text_bold(122, 82, "RF/GNSS SHIELD", COL_TEXT, 1);
            adv_display_text(122, 95, "DEFENSIVE RECON", COL_CYAN, 1);
            adv_display_text(122, 106, "CARDPUTER-ADV", COL_MUTED, 1);
        }

        /* Subtle bottom progress sweep */
        const int bx = 12, by = 122, bw = 216, bh = 6;
        adv_display_fill_rrect(bx, by, bw, bh, COL_PANEL);
        int pct = ((frame + 1) * 100) / (total_frames > 0 ? total_frames : 1);
        if (pct > 100) pct = 100;
        int fw = ((bw - 2) * pct) / 100;
        if (fw > 2) adv_display_fill_rrect(bx + 1, by + 1, fw, bh - 2, COL_CYAN);
    }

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
    if (st->privacy_mode) {
        adv_display_pill_bold(x, 1, "PRIV", COL_WHITE, COL_PURPLE, 3, 12);
    } else if (st->watch_hit) {
        adv_display_pill_bold(x, 1, "WATCH!", COL_BG, COL_AMBER, 3, 12);
    } else if (st->zone_conflict && st->zone_name[0]) {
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
    bool hw_csi = st->c6_connected || st->csi_s3_active;
    char lbl[16];
    uint16_t fg = COL_WHITE, bg = COL_BORDER;
    if (st->sentry_state == 11) {
        snprintf(lbl, sizeof(lbl), "BREACH!"); fg = COL_WHITE; bg = COL_RED;
    } else if (st->sentry_state == 10) {
        snprintf(lbl, sizeof(lbl), "ARMED"); fg = COL_BG; bg = COL_EMERALD;
    } else if (st->sentry_state >= 1 && st->sentry_state <= 5) {
        snprintf(lbl, sizeof(lbl), "ARM %us", st->sentry_state); fg = COL_BG; bg = COL_AMBER;
    } else if (hw_csi && st->csi_presence) {
        snprintf(lbl, sizeof(lbl), "PRESENCE"); fg = COL_WHITE; bg = COL_RED;
    } else if (hw_csi && st->csi_state == 0) {
        snprintf(lbl, sizeof(lbl), "CAL %u%%", st->csi_cal_pct); fg = COL_BG; bg = COL_AMBER;
    } else {
        snprintf(lbl, sizeof(lbl), "DISARMED"); fg = COL_WHITE; bg = COL_BORDER;
    }
    adv_display_pill_bold(3, 17, lbl, fg, bg, 4, 15);

    char buf[36];
    snprintf(buf, sizeof(buf), "%u%%", st->csi_mot);
    adv_display_text_bold(74, 18, buf, st->csi_mot >= st->csi_thresh ? COL_RED : COL_CYAN, 2);
    snprintf(buf, sizeof(buf), "THR:%u%%", st->csi_thresh);
    adv_display_text_bold(132, 18, buf, COL_AMBER, 1);
    snprintf(buf, sizeof(buf), "BR:%u", st->breach_cnt);
    adv_display_text_bold(192, 18, buf, st->breach_cnt ? COL_RED : COL_MUTED, 1);

    /* Graph / SCOPE / VITALS panel */
    const int gx0 = 3, gy0 = 35, gw = 234, gh = 66;
    adv_display_fill_rrect(gx0, gy0, gw, gh, COL_PANEL);
    adv_display_rrect(gx0, gy0, gw, gh,
                      (st->sentry_state == 11 || st->csi_presence) ? COL_RED : COL_BORDER);

    if (st->csi_view == 1) {
        /* ── SCOPE: 4-Path Spatial Multi-Transmitter Radar ── */
        int cx = gx0 + 46, cy = gy0 + 33, rad = 26;
        adv_display_circle(cx, cy, rad, COL_BORDER);
        adv_display_circle(cx, cy, rad / 2, COL_DIM_BAR);
        adv_display_hline(cx - rad, cy, rad * 2, COL_DIM_BAR);
        adv_display_vline(cx, cy - rad, rad * 2, COL_DIM_BAR);
        adv_display_fill_circle(cx, cy, 3, COL_CYAN);

        static const int dx[4] = {-1, 1, -1, 1};
        static const int dy[4] = {-1, -1, 1, 1};
        for (int i = 0; i < 4; i++) {
            uint8_t sc = st->csi_path_sc[i];
            bool active_p = (i < st->csi_targets) || (sc > 0) || (st->csi_path_id[i] != 0);
            uint16_t pc = !active_p ? COL_DIM_BAR
                        : (sc >= 45 ? COL_RED : (sc >= 18 ? COL_AMBER : COL_EMERALD));
            int beam = active_p ? (8 + (sc * 18) / 100) : 6;
            int ex = cx + dx[i] * beam;
            int ey = cy + dy[i] * beam;
            adv_display_line(cx, cy, ex, ey, pc);
            adv_display_fill_circle(ex, ey, active_p ? 3 : 2, pc);

            int rx = gx0 + 92;
            int ry = gy0 + 6 + i * 15;
            if (active_p) {
                if (st->csi_path_id[i]) {
                    snprintf(buf, sizeof(buf), "P%d %04X %3u%% %ddB",
                             i + 1, (unsigned)st->csi_path_id[i], sc, (int)st->csi_path_rssi[i]);
                } else {
                    snprintf(buf, sizeof(buf), "PATH %d  MOT:%3u%%", i + 1, sc);
                }
                adv_display_text_bold(rx, ry, buf, pc, 1);
            } else {
                snprintf(buf, sizeof(buf), "PATH %d  --", i + 1);
                adv_display_text(rx, ry, buf, COL_MUTED, 1);
            }
        }
        adv_display_text_bold(gx0 + 5, gy0 + 3, "SCOPE", COL_CYAN, 1);
    } else if (st->csi_view == 2) {
        /* ── VITALS: Experimental Breathing Rhythm Estimator (S3-CSI 20 Hz) ── */
        adv_display_text_bold(gx0 + 5, gy0 + 4, "VITALS (EXP)", COL_PURPLE, 1);
        if (st->csi_vit_bpm > 0) {
            snprintf(buf, sizeof(buf), "%u BPM (%u%%)", st->csi_vit_bpm, st->csi_vit_conf);
            adv_display_text_bold(gx0 + 112, gy0 + 4, buf, COL_EMERALD, 1);
        } else {
            adv_display_text(gx0 + 104, gy0 + 4,
                             st->csi_s3_active ? "Sit still (10s)..." : "Standalone S3-CSI",
                             COL_AMBER, 1);
        }
        if (st->csi_vit_wave_len >= 2) {
            int n = st->csi_vit_wave_len;
            int prev_x = 0, prev_y = 0;
            for (int i = 0; i < n; i++) {
                int px = gx0 + 5 + (i * (gw - 10)) / (n - 1);
                int v = st->csi_vit_wave[i];
                int py = (gy0 + gh - 5) - (v * (gh - 20)) / 100;
                if (i > 0) {
                    adv_display_line(prev_x, prev_y, px, py, COL_EMERALD);
                    adv_display_line(prev_x, prev_y - 1, px, py - 1, COL_CYAN);
                }
                prev_x = px; prev_y = py;
            }
        } else {
            adv_display_text(gx0 + 16, gy0 + 34, "Acquiring 20Hz chest envelope...", COL_MUTED, 1);
        }
    } else {
        /* ── GRAPH: Default Scrolling Motion Sparkline ── */
        if (hw_csi) {
            if (st->csi_state == 0) {
                snprintf(buf, sizeof(buf), "T:%u/4 CAL:%u%%", st->csi_targets, st->csi_cal_pct);
                adv_display_text_bold(gx0 + 5, gy0 + 4, buf, COL_AMBER, 1);
            } else {
                snprintf(buf, sizeof(buf), "T:%u R:%u%% A:%u P:%u",
                         st->csi_targets, st->csi_rel, st->csi_amp, st->csi_phase);
                adv_display_text(gx0 + 5, gy0 + 4, buf, COL_CYAN, 1);
            }
        }

        char mtag[16];
        if (st->c6_connected) {
            snprintf(mtag, sizeof(mtag), "WiFi6-CSI");
        } else if (st->csi_s3_active) {
            snprintf(mtag, sizeof(mtag), "S3-CSI c%u", st->csi_s3_ch);
        } else {
            snprintf(mtag, sizeof(mtag), "AP-RSSI");
        }
        adv_display_text_bold(gx0 + gw - adv_display_text_w(mtag, 1) - 8, gy0 + 4, mtag, COL_MUTED, 1);

        int ty = (gy0 + gh - 4) - ((int)st->csi_thresh * (gh - 14)) / 100;
        for (int xx = gx0 + 5; xx < gx0 + gw - 6; xx += 6) {
            adv_display_hline(xx, ty, 3, COL_AMBER);
        }

        if (st->csi_hist_len >= 2) {
            int n = st->csi_hist_len;
            bool hot = (st->sentry_state == 11 || st->csi_presence);
            uint16_t fcol = hot ? COL_FILL_R : COL_FILL_C;
            uint16_t lcol = hot ? COL_RED : COL_CYAN;
            int prev_x = 0, prev_y = 0;
            for (int i = 0; i < n; i++) {
                int px = gx0 + 5 + (i * (gw - 10)) / (n - 1);
                int v = st->csi_hist[i] > 100 ? 100 : st->csi_hist[i];
                int py = (gy0 + gh - 4) - (v * (gh - 14)) / 100;
                adv_display_vline(px, py, (gy0 + gh - 3) - py, fcol);
                if (i > 0) {
                    adv_display_line(prev_x, prev_y, px, py, lcol);
                    adv_display_line(prev_x, prev_y - 1, px, py - 1, lcol);
                }
                prev_x = px; prev_y = py;
            }
        }
    }

    /* Bottom status / calibration / breach bar */
    adv_display_fill_rrect(3, 104, 234, 17, COL_PANEL);
    adv_display_rrect(3, 104, 234, 17, COL_BORDER);
    if (hw_csi && st->csi_state == 0 && st->csi_cal_pct < 100) {
        int fw = (228 * st->csi_cal_pct) / 100;
        if (fw > 2) adv_display_fill_rrect(6, 107, fw, 11, COL_DIM_BAR);
        snprintf(buf, sizeof(buf), "Calibrating room %u%% (still)", st->csi_cal_pct);
        adv_display_text_bold(9, 109, buf, COL_AMBER, 1);
    } else if (st->breach_log_cnt > 0) {
        const gw_breach_t *b = &st->breach_log[st->breach_log_cnt - 1];
        snprintf(buf, sizeof(buf), "Breach: T+%lus (%u%%)", (unsigned long)b->uptime_s, b->peak);
        adv_display_text_bold(9, 109, buf, COL_RED, 1);
    } else if (hw_csi && st->csi_presence) {
        adv_display_text_bold(9, 109, "HUMAN PRESENCE LATCHED (15s)", COL_RED, 1);
    } else if (st->sentry_state == 10) {
        adv_display_text_bold(9, 109, "Perimeter armed & quiet", COL_EMERALD, 1);
    } else if (hw_csi && st->csi_state == 1) {
        adv_display_text_bold(9, 109, "Waiting for busy Wi-Fi TX...", COL_AMBER, 1);
    } else {
        adv_display_text_bold(9, 109, "Enter:ARM  R:15s MAD Cal", COL_TEXT, 1);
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
        char masked[24], lbl[14];
        adv_opsec_mask_name(st->fox_label[0] ? st->fox_label : "TARGET", masked, sizeof(masked), st->privacy_mode);
        clip_copy(lbl, sizeof(lbl), masked, 11);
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
        char masked[24], nm[14];
        adv_opsec_mask_name(em->label, masked, sizeof(masked), st->privacy_mode);
        clip_copy(nm, sizeof(nm), masked, 11);
        bool is_w = adv_opsec_is_watched(em->mac);
        bool is_i = adv_opsec_is_ignored(em->mac);
        adv_display_text_bold(26, ry + 5, nm, is_i ? COL_MUTED : (sel ? COL_WHITE : COL_TEXT), 1);
        if (is_w) {
            adv_display_pill_bold(114, ry + 2, "WTCH", COL_BG, COL_AMBER, 3, 12);
        } else if (is_i) {
            adv_display_pill_bold(114, ry + 2, "IGN", COL_WHITE, COL_BORDER, 3, 12);
        } else if (em->cam_score >= 35) {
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
        "Privacy Mode",
        "Security PIN",
        "Duress PIN",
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
                snprintf(val, sizeof(val), "%s", st->privacy_mode ? "MASKED" : "OFF");
                vc = st->privacy_mode ? COL_PURPLE : COL_MUTED;
                break;
            case 5:
                snprintf(val, sizeof(val), "%s", adv_opsec_pin_enabled() ? "LOCKED" : "SET");
                vc = adv_opsec_pin_enabled() ? COL_EMERALD : COL_AMBER;
                break;
            case 6:
                snprintf(val, sizeof(val), "%s", adv_opsec_duress_enabled() ? "ARMED" : "SET");
                vc = adv_opsec_duress_enabled() ? COL_RED : COL_MUTED;
                break;
            case 7:
                snprintf(val, sizeof(val), "%s", adv_c6_uart_name(st->uart_preset));
                vc = st->c6_connected ? COL_EMERALD : COL_AMBER;
                break;
            case 8:
                snprintf(val, sizeof(val), "%s", st->c6_connected ? (st->ap_on ? "ON" : "OFF") : "C6 ONLY");
                vc = st->c6_connected ? (st->ap_on ? COL_EMERALD : COL_MUTED) : COL_MUTED;
                break;
            case 9:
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

/* ── Konami Code Crimson Glitch Unlock Flash (~2.0s dramatic reveal) ───────── */
void adv_ui_vault_unlock(int frame)
{
    s_rng = 0xDEADBEEFu ^ (uint32_t)(frame * 1103515245u);
    adv_display_clear(COL_BG);
    bool settled = (frame >= 24);
    adv_display_rrect(2, 2, ADV_LCD_W - 4, ADV_LCD_H - 4, settled ? COL_EMERALD : COL_RED);

    if (!settled) {
        const uint16_t *spr = (frame & 1) ? s_spr_anubis : s_spr_ghost;
        blit_glitch_sprite(spr, (frame & 1) ? s_spr_ghost : s_spr_anubis, 45,
                           (ADV_LCD_W - ADV_SPR_SIZE) / 2, 6, 14, 6, true);
        for (int b = 0; b < 7; b++) {
            int gy = 8 + (int)(glitch_rand() % 116);
            int gw = 30 + (int)(glitch_rand() % 120);
            int gx = (int)(glitch_rand() % (uint32_t)(ADV_LCD_W - gw));
            adv_display_hline(gx, gy, gw, (b & 1) ? COL_RED : COL_PURPLE);
        }
    } else {
        int mg = (frame == 25 || frame == 42) ? 3 : 0;
        blit_glitch_sprite(s_spr_anubis, NULL, 0, (ADV_LCD_W - ADV_SPR_SIZE) / 2, 6, mg, mg, false);
    }

    adv_display_fill_rrect(20, 44, 200, 46, COL_BAR_BG);
    adv_display_rrect(20, 44, 200, 46, settled ? COL_EMERALD : COL_RED);
    adv_display_text_bold(42, 52, "// TSCM VAULT //", COL_RED, 1);
    if (frame >= 8) {
        adv_display_text_bold(50, 66, "ACCESS GRANTED", COL_EMERALD, 1);
    }
    if (settled) {
        adv_display_text(44, 79, "COUNTER-SURVEILLANCE", COL_MUTED, 1);
    }
    adv_display_flush();
}

/* ── Hidden Counter-Surveillance TSCM Vault UI ─────────────────────────────── */
static void draw_vault_topbar(const vault_state_t *vs, const char *title)
{
    adv_display_fill_rect(0, 0, ADV_LCD_W, 14, adv_rgb(28, 10, 18));
    adv_display_hline(0, 14, ADV_LCD_W, COL_RED);
    adv_display_pill_bold(3, 1, "VAULT", COL_WHITE, COL_RED, 3, 12);
    adv_display_text_bold(48, 3, title, COL_WHITE, 1);
    char chs[12];
    snprintf(chs, sizeof(chs), "CH%02u", vs->cur_ch);
    adv_display_text_bold(ADV_LCD_W - 32, 3, chs, COL_AMBER, 1);
}

static void draw_vault_bottombar(const char *hint, const char *toast)
{
    adv_display_fill_rect(0, 123, ADV_LCD_W, 12, adv_rgb(24, 10, 18));
    adv_display_hline(0, 123, ADV_LCD_W, COL_RED);
    char buf[42];
    if (toast && toast[0]) {
        clip_copy(buf, sizeof(buf), toast, 34);
        adv_display_text_bold(4, 126, buf, COL_AMBER, 1);
    } else {
        clip_copy(buf, sizeof(buf), hint, 38);
        adv_display_text(4, 126, buf, COL_MUTED, 1);
    }
}

void adv_ui_render_vault(
    const gw_state_t *st,
    const vault_state_t *vs,
    vault_tool_t tool,
    int cursor,
    const char *toast)
{
    adv_display_clear(COL_BG);
    char buf[44];

    if (tool == VAULT_TOOL_MENU) {
        draw_vault_topbar(vs, "TSCM SUITE");
        adv_display_fill_rrect(3, 17, 234, 104, COL_PANEL);
        adv_display_rrect(3, 17, 234, 104, COL_RED);

        static const char *items[6] = {
            "Wi-Fi Attack IDS",
            "TSCM Watchlist",
            "Room Bug Sweep",
            "13-Ch Frame Mon",
            "Probe / Stalker",
            "OPSEC Blackout",
        };
        if (cursor < 0) cursor = 0;
        if (cursor >= 6) cursor = 5;
        int start = cursor - 2;
        if (start > 1) start = 1;
        if (start < 0) start = 0;

        for (int r = 0; r < 5; r++) {
            int idx = start + r;
            int ry = 21 + r * 19;
            bool sel = (idx == cursor);
            if (sel) {
                adv_display_fill_rrect(7, ry, 226, 18, adv_rgb(46, 18, 32));
                adv_display_rrect(7, ry, 226, 18, COL_RED);
            }
            adv_display_text_bold(12, ry + 5, items[idx], sel ? COL_WHITE : COL_TEXT, 1);

            uint16_t vc = COL_CYAN;
            if (idx == 0) {
                bool al = vs->deauth_alert || vs->evil_twin_alert || vs->flood_alert;
                snprintf(buf, sizeof(buf), "%s", al ? "ALERT!" : "CLEAN");
                vc = al ? COL_RED : COL_EMERALD;
            } else if (idx == 1) {
                snprintf(buf, sizeof(buf), "HIT:%u", vs->tscm_cnt);
                vc = vs->tscm_cnt ? COL_AMBER : COL_MUTED;
            } else if (idx == 2) {
                snprintf(buf, sizeof(buf), "%s", vs->room_locked ? "LOCKED" : "OPEN");
                vc = vs->room_locked ? COL_EMERALD : COL_AMBER;
            } else if (idx == 3) {
                snprintf(buf, sizeof(buf), "%upps", (unsigned)(vs->bcn_pps + vs->prb_pps + vs->dat_pps));
            } else if (idx == 4) {
                snprintf(buf, sizeof(buf), "PRB:%u", vs->probe_cnt);
                vc = COL_PURPLE;
            } else {
                snprintf(buf, sizeof(buf), "STEALTH");
                vc = COL_RED;
            }
            int tw = (int)strlen(buf) * 7;
            adv_display_text_bold(228 - tw, ry + 5, buf, vc, 1);
        }
        draw_vault_bottombar(";/.:Sel Ent:Open Esc:Exit Vault", toast);
    } else if (tool == VAULT_TOOL_IDS) {
        draw_vault_topbar(vs, "WIFI ATTACK IDS");
        bool any = vs->deauth_alert || vs->evil_twin_alert || vs->flood_alert;
        adv_display_fill_rrect(3, 17, 234, 34, COL_PANEL);
        adv_display_rrect(3, 17, 234, 34, any ? COL_RED : COL_EMERALD);
        adv_display_pill_bold(8, 21, any ? "ATTACK!" : "PASSIVE OK",
                              any ? COL_WHITE : COL_BG, any ? COL_RED : COL_EMERALD, 4, 14);
        snprintf(buf, sizeof(buf), "DEA:%u/5s", vs->deauth_5s);
        adv_display_text_bold(110, 24, buf, vs->deauth_5s ? COL_RED : COL_TEXT, 1);
        snprintf(buf, sizeof(buf), "TOT:%lu  BCN:%u  PRB:%u",
                 (unsigned long)vs->deauth_total, vs->bcn_pps, vs->prb_pps);
        adv_display_text(8, 39, buf, COL_MUTED, 1);

        adv_display_fill_rrect(3, 55, 234, 65, COL_PANEL);
        adv_display_rrect(3, 55, 234, 65, COL_BORDER);
        if (vs->deauth_alert) {
            adv_display_text_bold(9, 61, "DEAUTH / DISASSOC FLOOD!", COL_RED, 1);
            snprintf(buf, sizeof(buf), "SRC: %s CH%u", vs->attacker_mac, vs->attacker_ch);
            adv_display_text_bold(9, 75, buf, COL_WHITE, 1);
        } else {
            adv_display_text_bold(9, 61, "Deauth/Disassoc: Quiet", COL_EMERALD, 1);
            snprintf(buf, sizeof(buf), "Last MAC: %s", vs->attacker_mac[0] ? vs->attacker_mac : "None");
            adv_display_text(9, 75, buf, COL_MUTED, 1);
        }
        if (vs->evil_twin_alert) {
            snprintf(buf, sizeof(buf), "EVIL TWIN: %s", vs->evil_ssid);
            adv_display_text_bold(9, 93, buf, COL_RED, 1);
        } else {
            adv_display_text_bold(9, 93, "Evil-Twin Clones: None", COL_EMERALD, 1);
        }
        snprintf(buf, sizeof(buf), "Mgmt Flood: %s", vs->flood_alert ? "DETECTED!" : "Normal");
        adv_display_text(9, 107, buf, vs->flood_alert ? COL_AMBER : COL_MUTED, 1);
        draw_vault_bottombar("C:Clear Alerts  Esc:Vault Menu", toast);
    } else if (tool == VAULT_TOOL_TSCM || tool == VAULT_TOOL_SWEEP) {
        bool is_sweep = (tool == VAULT_TOOL_SWEEP);
        draw_vault_topbar(vs, is_sweep ? "ROOM BUG SWEEP" : "TSCM WATCHLIST");

        adv_display_fill_rrect(3, 17, 234, 22, COL_PANEL);
        adv_display_rrect(3, 17, 234, 22, is_sweep && vs->room_locked ? COL_EMERALD : COL_BORDER);
        if (is_sweep) {
            if (vs->room_locked) {
                snprintf(buf, sizeof(buf), "LOCKED (%u base) | ANOM: %u", vs->room_base_cnt, vs->sweep_cnt);
                adv_display_text_bold(8, 24, buf, vs->sweep_cnt ? COL_RED : COL_EMERALD, 1);
            } else {
                adv_display_text_bold(8, 24, "Press R to LOCK room baseline", COL_AMBER, 1);
            }
        } else {
            snprintf(buf, sizeof(buf), "ALPR/Bodycam/Cam/Burst: %u hits", vs->tscm_cnt);
            adv_display_text_bold(8, 24, buf, vs->tscm_cnt ? COL_AMBER : COL_CYAN, 1);
        }

        adv_display_fill_rrect(3, 42, 234, 78, COL_PANEL);
        adv_display_rrect(3, 42, 234, 78, COL_BORDER);
        const vault_hit_t *hits = is_sweep ? vs->sweep_hits : vs->tscm_hits;
        int n = is_sweep ? vs->sweep_cnt : vs->tscm_cnt;
        if (n == 0) {
            adv_display_text_bold(16, 74, is_sweep ? "Room clean (no NEW/HOT RF)" : "No TSCM signatures flagged",
                                  COL_EMERALD, 1);
        } else {
            if (cursor < 0) cursor = 0;
            if (cursor >= n) cursor = n - 1;
            int start = cursor - 1;
            if (start > n - 4) start = n - 4;
            if (start < 0) start = 0;
            for (int r = 0; r < 4 && (start + r) < n; r++) {
                int idx = start + r;
                const vault_hit_t *h = &hits[idx];
                int ry = 45 + r * 18;
                bool sel = (idx == cursor);
                if (sel) {
                    adv_display_fill_rrect(6, ry, 228, 17, adv_rgb(46, 18, 32));
                    adv_display_rrect(6, ry, 228, 17, COL_RED);
                }
                uint16_t tbg = (h->conf == 3 || strcmp(h->tag, "NEW") == 0 || strcmp(h->tag, "HOT") == 0)
                             ? COL_RED : (h->conf == 1 ? COL_BORDER : COL_AMBER);
                char tagc[12];
                if (!is_sweep && h->conf >= 1 && h->conf <= 3) {
                    snprintf(tagc, sizeof(tagc), "%.5s%c", h->tag,
                             h->conf == 3 ? '!' : (h->conf == 2 ? '+' : '?'));
                } else {
                    snprintf(tagc, sizeof(tagc), "%.7s", h->tag);
                }
                adv_display_pill_bold(8, ry + 2, tagc, tbg == COL_AMBER ? COL_BG : COL_WHITE, tbg, 2, 12);
                char masked[24], nm[14];
                adv_opsec_mask_name(h->label, masked, sizeof(masked), st->privacy_mode);
                clip_copy(nm, sizeof(nm), masked, 11);
                adv_display_text_bold(64, ry + 5, nm, sel ? COL_WHITE : COL_TEXT, 1);
                snprintf(buf, sizeof(buf), "%4ddB", (int)h->rssi);
                adv_display_text_bold(186, ry + 5, buf, COL_CYAN, 1);
            }
        }
        draw_vault_bottombar(is_sweep ? "R:LockRoom Ent:Foxhunt Esc:Back" : ";/.:Sel Ent:Foxhunt Esc:Back", toast);
    } else if (tool == VAULT_TOOL_CHAN) {
        draw_vault_topbar(vs, "13-CH FRAME MON");
        adv_display_fill_rrect(3, 17, 234, 83, COL_PANEL);
        adv_display_rrect(3, 17, 234, 83, COL_BORDER);

        uint16_t mx = 10;
        for (int i = 0; i < 13; i++) if (vs->ch_pkts[i] > mx) mx = vs->ch_pkts[i];
        for (int i = 0; i < 13; i++) {
            int bh = (int)((vs->ch_pkts[i] * 62U) / mx);
            if (bh < 2 && vs->ch_pkts[i] > 0) bh = 2;
            int x0 = 10 + i * 17;
            uint16_t bc = ((i + 1) == vs->cur_ch) ? COL_WHITE
                        : (bh > 44 ? COL_RED : (bh > 24 ? COL_AMBER : COL_CYAN));
            if (bh > 0) adv_display_fill_rect(x0, 84 - bh, 12, bh, bc);
            if (i == 0 || i == 5 || i == 10 || i == 12) {
                snprintf(buf, sizeof(buf), "%d", i + 1);
                adv_display_text_bold(x0, 87, buf, COL_TEXT, 1);
            }
        }
        snprintf(buf, sizeof(buf), "BCN:%u  PRB:%u  DAT:%u  DEA:%u",
                 vs->bcn_pps, vs->prb_pps, vs->dat_pps, vs->dea_pps);
        adv_display_fill_rrect(3, 103, 234, 17, COL_PANEL);
        adv_display_rrect(3, 103, 234, 17, COL_BORDER);
        adv_display_text_bold(8, 108, buf, COL_TEXT, 1);
        draw_vault_bottombar("Auto-hopping Ch 1-13  Esc:Back", toast);
    } else if (tool == VAULT_TOOL_PROBES) {
        draw_vault_topbar(vs, "PROBE / STALKER");
        adv_display_fill_rrect(3, 17, 234, 19, COL_PANEL);
        adv_display_rrect(3, 17, 234, 19, COL_PURPLE);
        snprintf(buf, sizeof(buf), "Probes:%u  C6 Shadows:%u", vs->probe_cnt, st->shadow_cnt);
        adv_display_text_bold(8, 23, buf, COL_PURPLE, 1);

        adv_display_fill_rrect(3, 39, 234, 81, COL_PANEL);
        adv_display_rrect(3, 39, 234, 81, COL_BORDER);
        if (vs->probe_cnt == 0) {
            adv_display_text_bold(14, 72, "Listening for device probes...", COL_MUTED, 1);
        } else {
            int start = vs->probe_cnt > 4 ? (vs->probe_cnt - 4) : 0;
            for (int r = 0; r < 4 && (start + r) < vs->probe_cnt; r++) {
                const vault_probe_t *pr = &vs->probes[start + r];
                int ry = 43 + r * 18;
                char masked[24], nm[16];
                adv_opsec_mask_name(pr->ssid, masked, sizeof(masked), st->privacy_mode);
                clip_copy(nm, sizeof(nm), masked, 13);
                adv_display_text_bold(8, ry + 3, nm, COL_WHITE, 1);
                adv_display_text(106, ry + 3, st->privacy_mode ? "XX:XX:XX" : pr->mac_tail, COL_MUTED, 1);
                snprintf(buf, sizeof(buf), "x%u %ddB", pr->count, (int)pr->rssi);
                adv_display_text_bold(166, ry + 3, buf, COL_CYAN, 1);
            }
        }
        draw_vault_bottombar("C:Clear Probes  Esc:Vault Menu", toast);
    }

    adv_display_flush();
}

void adv_ui_pin_screen(const char *title, const char *subtitle,
                       int digits_entered, const char *err_msg, bool is_duress_setup)
{
    adv_display_clear(COL_BG);
    uint16_t accent = is_duress_setup ? COL_RED : COL_CYAN;
    adv_display_fill_rect(0, 0, ADV_LCD_W, 16, COL_BAR_BG);
    adv_display_hline(0, 16, ADV_LCD_W, accent);
    adv_display_text_bold(6, 4, title ? title : "GHOSTWATCH LOCKED", accent, 1);

    adv_display_fill_rrect(12, 24, 216, 84, COL_PANEL);
    adv_display_rrect(12, 24, 216, 84, accent);
    if (subtitle && subtitle[0]) {
        adv_display_text_bold(20, 32, subtitle, COL_TEXT, 1);
    }

    /* 4 crisp PIN digit boxes */
    for (int i = 0; i < 4; i++) {
        int bx = 38 + i * 44;
        bool filled = (i < digits_entered);
        adv_display_fill_rrect(bx, 50, 32, 30, filled ? COL_PANEL_HI : COL_BG);
        adv_display_rrect(bx, 50, 32, 30, filled ? accent : COL_BORDER);
        if (filled) {
            adv_display_fill_circle(bx + 16, 65, 5, accent);
        }
    }

    if (err_msg && err_msg[0]) {
        adv_display_text_bold(20, 88, err_msg, COL_RED, 1);
    } else {
        adv_display_text(20, 88, "Type 4 digits (0-9)", COL_MUTED, 1);
    }

    adv_display_fill_rect(0, 123, ADV_LCD_W, 12, COL_BAR_BG);
    adv_display_hline(0, 123, ADV_LCD_W, COL_BORDER);
    adv_display_text(6, 126, "0-9:Digit  Del:Back  `:Cancel", COL_MUTED, 1);
    adv_display_flush();
}
