"""GhostWatch Cardputer Zero — 320x170 RGB565 Tactical HUD Renderer (Pillow)."""

from __future__ import annotations

import math
import os
import random
import struct
from pathlib import Path
from typing import List, Optional, Tuple

from PIL import Image, ImageChops, ImageDraw, ImageFont

try:
    import numpy as np  # type: ignore
except ImportError:
    np = None

from gw_engine import GhostWatchState, LEVEL_NAMES

W, H = 320, 170

# Dark Tactical Palette
BG = (8, 13, 22)
PANEL = (16, 25, 42)
PANEL_HI = (24, 38, 64)
BAR_BG = (12, 19, 34)
BORDER = (34, 50, 78)
TEXT = (232, 240, 252)
MUTED = (130, 148, 176)
CYAN = (56, 189, 248)
EMERALD = (16, 185, 129)
AMBER = (245, 158, 11)
ORANGE = (249, 115, 22)
RED = (239, 68, 68)
PURPLE = (167, 139, 250)
WHITE = (255, 255, 255)

LEVEL_COLORS = (EMERALD, AMBER, ORANGE, RED)
PAGE_NAMES = (
    "SENTINEL",
    "2.4G SPEC",
    "SKYPLOT",
    "CSI SENTRY",
    "FOXHUNT",
    "DRONE/SHAD",
    "CONTROL",
)
PAGE_HINTS = (
    "1-7:Tab  </>:Page  S:Sim  Z:Zone  P:Priv",
    "1-7:Tab  </>:Page  S:Sim  R:Reset  P:Priv",
    "1-7:Tab  </>:Page  Z/Ent:SaveZone  P:Priv",
    "Ent:Arm  V:Scope  R:Cal  C:Clr  P:Priv",
    "Up/Dn:Sel  Ent:Hunt  W:Watch  I:Ign  X:Stop",
    "Up/Dn:Sel  Ent:Foxhunt  S:DroneSim  P:Priv",
    "Up/Dn:Move  Ent:Toggle/Run  P:Priv",
)

CONTROL_ITEMS = (
    ("sim", "Sim Mode"),
    ("zone", "Save RF Fingerprint Zone"),
    ("sentry", "CSI Perimeter Sentry"),
    ("geiger", "Geiger Speaker Audio"),
    ("privacy", "Privacy / Filming Mode"),
    ("wigle", "Export WiGLE v1.4 CSV"),
    ("pin", "Boot Security PIN"),
    ("duress", "Silent Duress PIN"),
    ("ap", "Ghost Board SoftAP"),
    ("led", "Ghost Board LED Mode"),
    ("rebase", "Reset RF / GNSS Baseline"),
    ("quit", "Quit GhostWatch"),
)


def _load_font(size: int, bold: bool = False) -> ImageFont.ImageFont:
    candidates = (
        [
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "C:/Windows/Fonts/segoeuib.ttf",
            "C:/Windows/Fonts/arialbd.ttf",
        ]
        if bold
        else [
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
        ]
    )
    for path in candidates:
        if os.path.exists(path):
            try:
                return ImageFont.truetype(path, size)
            except Exception:
                continue
    return ImageFont.load_default()


def _load_mono(size: int, bold: bool = False) -> ImageFont.ImageFont:
    candidates = (
        [
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
            "C:/Windows/Fonts/consolab.ttf",
        ]
        if bold
        else [
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
            "C:/Windows/Fonts/consola.ttf",
        ]
    )
    for path in candidates:
        if os.path.exists(path):
            try:
                return ImageFont.truetype(path, size)
            except Exception:
                continue
    return _load_font(size, bold=bold)


def image_to_rgb565(img: Image.Image) -> bytes:
    """Convert a 320x170 RGB Pillow Image into little-endian RGB565 framebuffer bytes."""
    rgb = img if img.mode == "RGB" else img.convert("RGB")
    if np is not None:
        arr = np.asarray(rgb, dtype=np.uint16)
        r = (arr[:, :, 0] & 0xF8) << 8
        g = (arr[:, :, 1] & 0xFC) << 3
        b = arr[:, :, 2] >> 3
        return (r | g | b).astype("<u2").tobytes()
    raw = rgb.tobytes()
    out = bytearray(W * H * 2)
    j = 0
    for i in range(0, len(raw), 3):
        val = ((raw[i] & 0xF8) << 8) | ((raw[i + 1] & 0xFC) << 3) | (raw[i + 2] >> 3)
        struct.pack_into("<H", out, j, val)
        j += 2
    return bytes(out)


class GhostWatchUI:
    """Renders all 7 GhostWatch screens cleanly into 320x170 RGB images."""

    def __init__(self):
        self.f_xs = _load_font(9, bold=False)
        self.f_sm = _load_font(10, bold=False)
        self.f_sm_b = _load_font(10, bold=True)
        self.f_md = _load_font(12, bold=True)
        self.f_lg = _load_font(16, bold=True)
        self.f_xl = _load_font(22, bold=True)
        self.f_mono = _load_mono(10, bold=False)
        self.f_mono_b = _load_mono(10, bold=True)
        self._spr: dict[str, Image.Image] = {}
        assets_dir = Path(__file__).resolve().parent / "assets"
        for key in ("rabbit", "anubis", "ghost"):
            p = assets_dir / f"{key}.png"
            if p.exists():
                try:
                    self._spr[key] = Image.open(p).convert("RGB")
                except Exception:
                    pass

    @staticmethod
    def _glitch_blit(
        canvas: Image.Image,
        spr_a: Image.Image,
        spr_b: Optional[Image.Image],
        mix_b: float,
        ox: int,
        oy: int,
        tear: int,
        chroma: int,
        rng: random.Random,
    ) -> None:
        w, h = spr_a.size
        src = spr_a.copy()
        if spr_b is not None and mix_b > 0.0:
            y = 0
            while y < h:
                bh = rng.randint(3, 9)
                if rng.random() < mix_b:
                    strip = spr_b.crop((0, y, w, min(h, y + bh)))
                    src.paste(strip, (0, y))
                y += bh
        if chroma > 0:
            r, g, b = src.split()
            r = ImageChops.offset(r, -chroma, 0)
            b = ImageChops.offset(b, chroma, 0)
            src = Image.merge("RGB", (r, g, b))
        if tear > 0:
            y = 0
            while y < h:
                bh = rng.randint(3, 10)
                dx = rng.randint(-tear, tear) if rng.random() < 0.6 else 0
                strip = src.crop((0, y, w, min(h, y + bh)))
                canvas.paste(strip, (ox + dx, oy + y))
                y += bh
        else:
            canvas.paste(src, (ox, oy))

    def render_splash(self, frame: int, total_frames: int = 56) -> Image.Image:
        """Render cyberpunk glitch splash: Rabbit-Labs -> Anubis Darkwatch -> GhostWatch."""
        rng = random.Random(0x51A50000 + frame * 7919)
        img = Image.new("RGB", (W, H), (6, 10, 18))
        d = ImageDraw.Draw(img)
        d.rounded_rectangle([2, 2, W - 3, H - 3], radius=5, outline=(26, 40, 62))

        spr_r = self._spr.get("rabbit")
        spr_a = self._spr.get("anubis")
        spr_g = self._spr.get("ghost")
        cx = (W - 128) // 2

        if frame < 12 and spr_r:
            chroma = max(0, 6 - frame) if frame < 6 else (3 if frame == 10 else 0)
            tear = max(0, 12 - frame * 2) if frame < 5 else (5 if frame == 10 else 0)
            self._glitch_blit(img, spr_r, None, 0.0, cx, 10, tear, chroma, rng)
            if frame >= 3:
                d.text((112, 144), "RABBIT-LABS", fill=CYAN, font=self.f_md)
        elif frame < 24 and spr_r and spr_a:
            p = (frame - 12) / 12.0
            amp = int(5 + (0.5 - abs(p - 0.5)) * 24)
            self._glitch_blit(img, spr_r, spr_a, p, cx, 10, amp, rng.randint(4, 9), rng)
            for b in range(6):
                gy = rng.randint(10, 142)
                gw = rng.randint(30, 150)
                gx = rng.randint(6, W - gw - 6)
                d.line([gx, gy, gx + gw, gy], fill=RED if (b & 1) else CYAN, width=2)
            d.text((100, 144), "// SIGNAL MORPH" if (frame & 1) else "// SYNCING RF..", fill=RED, font=self.f_mono_b)
        elif frame < 32 and spr_a:
            jit = (frame - 28) * 3 if frame >= 29 else 0
            chr_px = 3 if frame == 24 else (4 if frame >= 29 else 0)
            self._glitch_blit(img, spr_a, None, 0.0, cx, 10, jit, chr_px, rng)
            d.text((92, 144), "ANUBIS DARKWATCH", fill=RED, font=self.f_md)
        elif frame < 42 and spr_a and spr_g:
            k = frame - 32
            p = k / 10.0
            ox = int(cx - (cx - 14) * p)
            src_a = spr_r if (k in (3, 7) and spr_r) else spr_a
            self._glitch_blit(img, src_a, spr_g, p, ox, 14, max(2, 14 - k), max(2, 6 - k // 2), rng)
            for b in range(7):
                gy = rng.randint(10, 148)
                gw = rng.randint(25, 130)
                gx = rng.randint(6, W - gw - 6)
                d.line([gx, gy, gx + gw, gy], fill=(EMERALD, CYAN, RED)[b % 3], width=2)
        else:
            k = max(0, frame - 42)
            bob = int(round(math.sin(k * 0.25) * 2.5))
            mg = 3 if k in (0, 18, 36) else 0
            if spr_g:
                self._glitch_blit(img, spr_g, None, 0.0, 14, 14 + bob, mg, mg, rng)
            glyphs = "#$%@01X7*+"
            w1 = "".join(ch if i <= k else (rng.choice(glyphs) if i == k + 1 else "") for i, ch in enumerate("GHOST"))
            w2 = "".join(ch if i <= k - 3 else (rng.choice(glyphs) if i == k - 2 else "") for i, ch in enumerate("WATCH"))
            d.text((156, 22), w1, fill=CYAN, font=self.f_xl)
            d.text((156, 48), w2, fill=WHITE, font=self.f_xl)
            if k >= 4:
                self._pill(d, 156, 80, "v3.0", BG, EMERALD, self.f_sm_b, pad_x=6, h=15)
                d.text((198, 82), "SENTINEL", fill=AMBER, font=self.f_sm_b)
            if k >= 7:
                d.text((156, 102), "RF / GNSS SHIELD", fill=TEXT, font=self.f_sm_b)
                d.text((156, 117), "DEFENSIVE RECON", fill=CYAN, font=self.f_xs)
                d.text((156, 130), "CARDPUTER ZERO", fill=MUTED, font=self.f_xs)
            pct = min(100, int(((frame + 1) * 100) / max(1, total_frames)))
            d.rounded_rectangle([14, 154, W - 14, 161], radius=3, fill=PANEL)
            fw = int(((W - 30) * pct) / 100)
            if fw > 2:
                d.rounded_rectangle([15, 155, 15 + fw, 160], radius=2, fill=CYAN)

        return img

    @staticmethod
    def _clip(text: str, max_chars: int) -> str:
        return text if len(text) <= max_chars else text[: max_chars - 1] + "~"

    def _pill(
        self,
        d: ImageDraw.ImageDraw,
        x: int,
        y: int,
        text: str,
        fg: Tuple[int, int, int],
        bg: Tuple[int, int, int],
        font: Optional[ImageFont.ImageFont] = None,
        pad_x: int = 5,
        h: int = 13,
    ) -> int:
        f = font or self.f_xs
        bbox = d.textbbox((0, 0), text, font=f)
        tw = bbox[2] - bbox[0]
        th = bbox[3] - bbox[1]
        w = tw + pad_x * 2
        d.rounded_rectangle([x, y, x + w, y + h], radius=3, fill=bg)
        ty = y + (h - th) // 2 - bbox[1]
        d.text((x + pad_x, ty), text, fill=fg, font=f)
        return w

    def render(
        self,
        st: GhostWatchState,
        page: int,
        fox_cursor: int = 0,
        shadow_cursor: int = 0,
        ctrl_cursor: int = 0,
        toast: str = "",
        opsec=None,
    ) -> Image.Image:
        img = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(img)

        self._draw_topbar(d, st, page)

        if page == 0:
            self._draw_sentinel(d, st)
        elif page == 1:
            self._draw_spectrum(d, st)
        elif page == 2:
            self._draw_skyplot(d, st)
        elif page == 3:
            self._draw_sentry(d, st)
        elif page == 4:
            self._draw_foxhunt(d, st, fox_cursor, opsec=opsec)
        elif page == 5:
            self._draw_drones_shadow(d, st, shadow_cursor)
        else:
            self._draw_control(d, st, ctrl_cursor, opsec=opsec)

        self._draw_bottombar(d, page, toast)
        return img

    def _draw_topbar(self, d: ImageDraw.ImageDraw, st: GhostWatchState, page: int) -> None:
        d.rectangle([0, 0, W, 17], fill=BAR_BG)
        d.line([0, 17, W, 17], fill=BORDER, width=1)

        d.text((5, 2), "GHOSTWATCH", fill=CYAN, font=self.f_sm_b)

        # Link / Mode pill
        if st.board_connected:
            x = 84 + self._pill(d, 82, 2, "C6 BOARD", BG, EMERALD, self.f_xs, pad_x=4, h=13)
        else:
            x = 84 + self._pill(d, 82, 2, "STANDALONE", BG, CYAN, self.f_xs, pad_x=4, h=13)

        # Zone, Sim, Privacy, or Watchlist indicator
        if st.privacy_mode:
            self._pill(d, x + 2, 2, "PRIV", WHITE, PURPLE, self.f_xs, pad_x=4, h=13)
        elif st.watch_hit:
            self._pill(d, x + 2, 2, "WATCH!", BG, AMBER, self.f_xs, pad_x=4, h=13)
        elif st.zone_conflict:
            self._pill(d, x + 2, 2, f"ZN:{self._clip(st.zone_name, 7)}!", WHITE, RED, self.f_xs, pad_x=4, h=13)
        elif st.sim_mode != "off":
            self._pill(d, x + 2, 2, f"SIM:{st.sim_mode.upper()[:6]}", BG, AMBER, self.f_xs, pad_x=4, h=13)
        elif st.zone_name:
            self._pill(
                d, x + 2, 2, f"ZN:{self._clip(st.zone_name, 6)} {st.zone_pct}%", BG, EMERALD, self.f_xs, pad_x=4, h=13
            )

        # Right side page indicator
        p_txt = f"{page + 1}/7 {PAGE_NAMES[page]}"
        bbox = d.textbbox((0, 0), p_txt, font=self.f_xs)
        tw = bbox[2] - bbox[0]
        d.text((W - tw - 5, 3), p_txt, fill=MUTED, font=self.f_xs)

    def _draw_bottombar(self, d: ImageDraw.ImageDraw, page: int, toast: str) -> None:
        d.rectangle([0, 156, W, H], fill=BAR_BG)
        d.line([0, 156, W, 156], fill=BORDER, width=1)
        if toast:
            d.text((6, 158), self._clip(toast, 52), fill=AMBER, font=self.f_xs)
        else:
            d.text((6, 158), PAGE_HINTS[page], fill=MUTED, font=self.f_xs)

    # ── Page 0: SENTINEL ──────────────────────────────────────────────────────
    def _draw_sentinel(self, d: ImageDraw.ImageDraw, st: GhostWatchState) -> None:
        lvl = max(0, min(3, st.level))
        col = LEVEL_COLORS[lvl]

        # Top Threat Hero Card
        d.rounded_rectangle([6, 21, 314, 66], radius=5, fill=PANEL, outline=col if lvl >= 2 else BORDER)
        self._pill(d, 12, 26, LEVEL_NAMES[lvl], BG if lvl < 3 else WHITE, col, self.f_sm_b, pad_x=6, h=16)
        d.text((92, 23), f"{st.score:3d}%", fill=col, font=self.f_lg)

        # Compact right telemetry stats
        d.text(
            (152, 25),
            f"SV:{st.sats:2d}  SNR:{st.snr_mean:4.1f}  JAC:{st.jacc_pct:3d}%",
            fill=TEXT,
            font=self.f_mono,
        )
        cam_col = RED if st.cam_suspects > 0 else MUTED
        d.text(
            (152, 38),
            f"W:{st.wifi_cnt:2d} B:{st.ble_cnt:2d} 15.4:{st.i154_cnt:2d}  CAM:{st.cam_suspects}",
            fill=cam_col if st.cam_suspects > 0 else MUTED,
            font=self.f_mono,
        )

        # Progress bar
        bx0, by0, bx1, by1 = 12, 54, 308, 61
        d.rounded_rectangle([bx0, by0, bx1, by1], radius=3, fill=BG)
        fw = int((bx1 - bx0) * max(0, min(100, st.score)) / 100)
        if fw > 2:
            d.rounded_rectangle([bx0, by0, bx0 + fw, by1], radius=3, fill=col)

        # 6-Sensor Mini Cards
        detectors = (
            ("RF", st.s_rf),
            ("KIN", st.s_kin),
            ("SNR", st.s_snr),
            ("CLK", st.s_clk),
            ("CON", st.s_con),
            ("JAM", st.s_jam),
        )
        cw = 48
        gap = 4
        for idx, (lbl, val) in enumerate(detectors):
            x0 = 6 + idx * (cw + gap)
            y0, y1 = 71, 126
            vcol = RED if val >= 70 else (AMBER if val >= 35 else EMERALD)
            d.rounded_rectangle([x0, y0, x0 + cw, y1], radius=4, fill=PANEL, outline=vcol if val >= 45 else BORDER)
            d.text((x0 + 5, y0 + 3), lbl, fill=MUTED, font=self.f_xs)
            # Vertical gauge bar
            gx0, gy0, gx1, gy1 = x0 + 6, y0 + 17, x0 + cw - 6, y1 - 15
            d.rounded_rectangle([gx0, gy0, gx1, gy1], radius=2, fill=BG)
            gh = int((gy1 - gy0) * max(0, min(100, val)) / 100)
            if gh > 0:
                d.rounded_rectangle([gx0, gy1 - gh, gx1, gy1], radius=2, fill=vcol)
            d.text((x0 + 13, y1 - 13), f"{val:3d}", fill=vcol if val > 0 else TEXT, font=self.f_mono)

        # Summary strip
        d.rounded_rectangle([6, 131, 314, 152], radius=4, fill=PANEL, outline=BORDER)
        d.ellipse([12, 138, 19, 145], fill=col)
        d.text((25, 135), self._clip(st.summary, 44), fill=TEXT, font=self.f_sm)

    # ── Page 1: 2.4G SPECTRUM ─────────────────────────────────────────────────
    def _draw_spectrum(self, d: ImageDraw.ImageDraw, st: GhostWatchState) -> None:
        d.text((6, 20), "2.4G SPECTRUM (Ch 11-26)", fill=TEXT, font=self.f_sm_b)
        dcol = RED if st.ed_delta_db >= 14 else (AMBER if st.ed_delta_db >= 8 else CYAN)
        d.text((196, 20), f"PK:{st.ed_peak_dbm:3d}  d:{st.ed_delta_db:+4.1f}dB", fill=dcol, font=self.f_mono)

        # Chart area
        cx0, cy0, cx1, cy1 = 6, 34, 314, 132
        d.rounded_rectangle([cx0, cy0, cx1, cy1], radius=4, fill=PANEL, outline=BORDER)

        plot_x0, plot_y0, plot_y1 = 30, 40, 118
        for db in (-90, -70, -50, -30):
            frac = (db + 96) / 76.0
            yy = int(plot_y1 - frac * (plot_y1 - plot_y0))
            d.line([plot_x0, yy, cx1 - 6, yy], fill=(24, 36, 56), width=1)
            d.text((8, yy - 5), f"{db}", fill=MUTED, font=self.f_xs)

        bw = 14
        bgap = 3
        for i in range(16):
            db = max(-96, min(-20, st.ed_dbm[i]))
            base = max(-96.0, min(-20.0, st.ed_base[i]))
            delta = db - base
            frac = (db + 96) / 76.0
            bh = max(2, int(frac * (plot_y1 - plot_y0)))
            x0 = plot_x0 + 4 + i * (bw + bgap)
            y0 = plot_y1 - bh

            if delta >= 14 or db >= -46:
                bcol = RED
            elif delta >= 8 or db >= -60:
                bcol = AMBER
            elif db >= -76:
                bcol = CYAN
            else:
                bcol = EMERALD

            d.rectangle([x0, y0, x0 + bw, plot_y1], fill=bcol)

            # Baseline marker tick
            bfrac = (base + 96.0) / 76.0
            by = int(plot_y1 - bfrac * (plot_y1 - plot_y0))
            d.line([x0 - 1, by, x0 + bw + 1, by], fill=WHITE, width=1)

            if i in (0, 3, 6, 9, 12, 15):
                d.text((x0 + 1, plot_y1 + 2), str(11 + i), fill=MUTED, font=self.f_xs)

        # Bottom metrics pills
        y = 137
        x = 6
        x += self._pill(d, x, y, f"WiFi:{st.wifi_cnt}", CYAN, PANEL, self.f_mono, pad_x=6, h=15) + 5
        x += self._pill(d, x, y, f"BLE:{st.ble_cnt}", PURPLE, PANEL, self.f_mono, pad_x=6, h=15) + 5
        x += self._pill(d, x, y, f"15.4:{st.i154_cnt}", EMERALD, PANEL, self.f_mono, pad_x=6, h=15) + 5
        jcol = RED if st.s_jam >= 60 else (AMBER if st.s_jam >= 30 else EMERALD)
        self._pill(d, x, y, f"JAM:{st.s_jam}%", jcol, PANEL, self.f_mono_b, pad_x=6, h=15)

    # ── Page 2: SKYPLOT & RF ZONE ─────────────────────────────────────────────
    def _draw_skyplot(self, d: ImageDraw.ImageDraw, st: GhostWatchState) -> None:
        # Left Polar Radar
        cx, cy, r = 74, 88, 56
        d.rounded_rectangle([6, 21, 142, 153], radius=5, fill=PANEL, outline=BORDER)
        for ring in (r, int(r * 0.66), int(r * 0.33)):
            d.ellipse([cx - ring, cy - ring, cx + ring, cy + ring], outline=(38, 58, 90), width=1)
        d.line([cx - r, cy, cx + r, cy], fill=(32, 48, 74), width=1)
        d.line([cx, cy - r, cx, cy + r], fill=(32, 48, 74), width=1)
        d.text((cx - 3, cy - r - 9), "N", fill=CYAN, font=self.f_xs)
        d.text((cx - 3, cy + r + 1), "S", fill=MUTED, font=self.f_xs)
        d.text((cx + r + 2, cy - 5), "E", fill=MUTED, font=self.f_xs)
        d.text((cx - r - 9, cy - 5), "W", fill=MUTED, font=self.f_xs)

        cmap = {"G": CYAN, "R": AMBER, "E": EMERALD, "B": PURPLE}
        for sat in st.sky_sats[:20]:
            el = max(0, min(90, sat.el))
            rad = r * (90.0 - el) / 90.0
            ang = math.radians(sat.az - 90.0)
            sx = int(cx + rad * math.cos(ang))
            sy = int(cy + rad * math.sin(ang))
            scol = cmap.get(sat.constell, CYAN)
            dot_r = 4 if sat.snr >= 35 else (3 if sat.snr >= 20 else 2)
            d.ellipse([sx - dot_r, sy - dot_r, sx + dot_r, sy + dot_r], fill=scol, outline=BG)
            if sat.snr >= 30:
                d.text((sx + 4, sy - 5), str(sat.prn), fill=TEXT, font=self.f_xs)

        if not st.sky_sats:
            d.text((34, 82), "NO GNSS SATS", fill=MUTED, font=self.f_sm)

        # Right Top Card: GNSS Fix
        d.rounded_rectangle([147, 21, 314, 86], radius=5, fill=PANEL, outline=BORDER)
        if st.sim_mode != "off":
            self._pill(d, 153, 25, f"SIM: {st.sim_mode.upper()}", BG, AMBER, self.f_xs, pad_x=5, h=13)
        elif st.has_fix:
            self._pill(d, 153, 25, "3D GNSS FIX", BG, EMERALD, self.f_xs, pad_x=5, h=13)
        else:
            self._pill(d, 153, 25, "NO GPS FIX", TEXT, BORDER, self.f_xs, pad_x=5, h=13)

        d.text((246, 26), f"SV:{st.sats:2d}", fill=CYAN, font=self.f_mono_b)
        if st.has_fix:
            d.text((153, 42), f"LAT {st.lat:9.5f}", fill=TEXT, font=self.f_mono)
            d.text((153, 54), f"LON {st.lon:9.5f}", fill=TEXT, font=self.f_mono)
            d.text((153, 68), f"SNR {st.snr_mean:4.1f}  SD {st.snr_sd:3.1f}", fill=MUTED, font=self.f_mono)
        else:
            d.text((153, 45), "Plug USB/Grove GPS or", fill=MUTED, font=self.f_xs)
            d.text((153, 57), "press S for Indoor Sim", fill=MUTED, font=self.f_xs)
            d.text((153, 70), f"Disp: {int(st.disp_m)}m  Jacc: {st.jacc_pct}%", fill=CYAN, font=self.f_xs)

        # Right Bottom Card: RF Fingerprint Zone
        zborder = RED if st.zone_conflict else BORDER
        d.rounded_rectangle([147, 91, 314, 153], radius=5, fill=PANEL, outline=zborder)
        d.text((153, 95), "RF FINGERPRINT ZONE", fill=CYAN, font=self.f_xs)
        if st.zone_conflict:
            self._pill(d, 153, 108, f"SPOOF! {st.zone_name} {st.zone_pct}%", WHITE, RED, self.f_xs, pad_x=5, h=14)
        elif st.zone_name:
            self._pill(d, 153, 108, f"{st.zone_name} ({st.zone_pct}% match)", BG, EMERALD, self.f_xs, pad_x=5, h=14)
        else:
            d.text((153, 110), "Unmapped RF area", fill=MUTED, font=self.f_sm)

        d.text((153, 127), f"Saved Zones: {st.zone_saved_cnt}/8", fill=TEXT, font=self.f_xs)
        # Constellation legend
        d.text((153, 140), "G:GPS", fill=CYAN, font=self.f_xs)
        d.text((192, 140), "R:GLO", fill=AMBER, font=self.f_xs)
        d.text((232, 140), "E:GAL", fill=EMERALD, font=self.f_xs)
        d.text((272, 140), "B:BDS", fill=PURPLE, font=self.f_xs)

    # ── Page 3: CSI PERIMETER SENTRY ──────────────────────────────────────────
    def _draw_sentry(self, d: ImageDraw.ImageDraw, st: GhostWatchState) -> None:
        # Top status banner
        if st.sentry_state == 11:
            s_lbl, s_fg, s_bg = "BREACH!", WHITE, RED
        elif st.sentry_state == 10:
            s_lbl, s_fg, s_bg = "ARMED", BG, EMERALD
        elif 1 <= st.sentry_state <= 5:
            s_lbl, s_fg, s_bg = f"ARMING {st.sentry_state}s", BG, AMBER
        else:
            s_lbl, s_fg, s_bg = "DISARMED", TEXT, BORDER

        self._pill(d, 6, 22, s_lbl, s_fg, s_bg, self.f_sm_b, pad_x=7, h=16)
        mcol = RED if st.csi_mot >= st.csi_thresh else CYAN
        d.text((92, 24), f"MOT:{st.csi_mot:3d}%", fill=mcol, font=self.f_mono_b)
        d.text((162, 24), f"THR:{st.csi_thresh:2d}%", fill=AMBER, font=self.f_mono)
        bcol = RED if st.breach_cnt > 0 else MUTED
        d.text((228, 24), f"BREACH:{st.breach_cnt}", fill=bcol, font=self.f_mono_b)

        # Motion Sparkline Graph OR 4-Path Spatial SCOPE Radar
        gx0, gy0, gx1, gy1 = 6, 43, 314, 125
        d.rounded_rectangle([gx0, gy0, gx1, gy1], radius=5, fill=PANEL, outline=RED if (st.sentry_state == 11 or st.csi_presence) else BORDER)

        if st.csi_view == 1:
            # 4-Quadrant Multi-Path Spatial Radar (SCOPE)
            cx, cy, rad = gx0 + 62, (gy0 + gy1) // 2, 34
            d.ellipse([cx - rad, cy - rad, cx + rad, cy + rad], outline=BORDER)
            d.ellipse([cx - rad // 2, cy - rad // 2, cx + rad // 2, cy + rad // 2], outline=(24, 38, 58))
            d.line([cx - rad, cy, cx + rad, cy], fill=(24, 38, 58))
            d.line([cx, cy - rad, cx, cy + rad], fill=(24, 38, 58))
            d.ellipse([cx - 3, cy - 3, cx + 3, cy + 3], fill=CYAN)
            d.text((gx0 + 6, gy0 + 4), "SCOPE", fill=CYAN, font=self.f_xs)

            dirs = ((-1, -1), (1, -1), (-1, 1), (1, 1))
            for i in range(4):
                sc = st.csi_path_sc[i] if i < len(st.csi_path_sc) else 0
                active_p = (i < st.csi_targets) or (sc > 0)
                pc = (40, 56, 78) if not active_p else (RED if sc >= 45 else (AMBER if sc >= 18 else EMERALD))
                beam = int(10 + (min(100, sc) / 100.0) * 22) if active_p else 8
                ex = cx + dirs[i][0] * beam
                ey = cy + dirs[i][1] * beam
                d.line([cx, cy, ex, ey], fill=pc, width=2)
                d.ellipse([ex - 3, ey - 3, ex + 3, ey + 3], fill=pc)

                ry = gy0 + 8 + i * 18
                rx = gx0 + 122
                d.text((rx, ry), f"PATH {i + 1}", fill=WHITE if active_p else MUTED, font=self.f_mono_b)
                bx0, bx1 = rx + 54, gx1 - 44
                d.rounded_rectangle([bx0, ry + 2, bx1, ry + 11], radius=2, fill=BG)
                if active_p and sc > 0:
                    fw = max(2, int((bx1 - bx0 - 2) * min(100, sc) / 100.0))
                    d.rounded_rectangle([bx0 + 1, ry + 3, bx0 + 1 + fw, ry + 10], radius=2, fill=pc)
                d.text((bx1 + 6, ry), f"{sc:3d}%" if active_p else " --", fill=pc if active_p else MUTED, font=self.f_mono_b)
        else:
            # Mode + Multi-Path DSP stats inside top of graph
            mode_tag = "WiFi6-CSI" if st.board_connected else "AP-RSSI"
            if st.board_connected and st.csi_targets > 0:
                st_lbl = ("CAL", "LOW", "STILL", "MAYBE", "MOTION")[min(4, max(0, st.csi_state))]
                dsp_txt = (
                    f"T:{st.csi_targets} R:{st.csi_rel}%  A:{st.csi_amp} P:{st.csi_phase} C:{st.csi_corr}"
                    if st.csi_state != 0
                    else f"CAL {st.csi_cal_pct}% ({st.csi_targets} TX)"
                )
                d.text((gx0 + 6, gy0 + 4), dsp_txt, fill=AMBER if st.csi_state == 0 else CYAN, font=self.f_xs)
                if st.csi_presence:
                    self._pill(d, gx1 - 122, gy0 + 3, "PRESENCE", WHITE, RED, self.f_xs, pad_x=4, h=11)
                else:
                    d.text((gx1 - 108, gy0 + 4), st_lbl, fill=EMERALD if st.csi_state == 2 else AMBER, font=self.f_xs)
            d.text((gx1 - 56, gy0 + 4), mode_tag, fill=MUTED, font=self.f_xs)

            # Threshold dashed line
            ty = int((gy1 - 4) - (st.csi_thresh / 100.0) * (gy1 - gy0 - 10))
            for xx in range(gx0 + 6, gx1 - 6, 8):
                d.line([xx, ty, min(xx + 4, gx1 - 6), ty], fill=AMBER, width=1)

            # Plot history
            hist = st.csi_hist[-60:] if st.csi_hist else [0]
            if len(hist) >= 2:
                pts = []
                span_x = (gx1 - gx0 - 12)
                span_y = (gy1 - gy0 - 12)
                for idx, v in enumerate(hist):
                    px = int(gx0 + 6 + idx * span_x / max(1, len(hist) - 1))
                    py = int((gy1 - 4) - (max(0, min(100, v)) / 100.0) * span_y)
                    pts.append((px, py))
                # Subtle fill polygon
                poly = [(pts[0][0], gy1 - 3)] + pts + [(pts[-1][0], gy1 - 3)]
                hot = (st.sentry_state == 11 or st.csi_presence)
                fill_col = (55, 22, 30) if hot else (16, 45, 68)
                d.polygon(poly, fill=fill_col)
                line_col = RED if hot else CYAN
                d.line(pts, fill=line_col, width=2)

        # Bottom breach / calibration status card
        d.rounded_rectangle([6, 130, 314, 152], radius=4, fill=PANEL, outline=BORDER)
        if st.board_connected and st.csi_state == 0 and st.csi_cal_pct < 100:
            d.text((12, 135), f"Calibrating empty room: {st.csi_cal_pct}% (stay still)", fill=AMBER, font=self.f_sm)
        elif st.breach_log:
            recent = "  ".join(f"T+{ts}s({pk}%)" for ts, pk in st.breach_log[-3:])
            d.text((12, 135), f"Log: {recent}", fill=RED, font=self.f_mono)
        elif st.board_connected and st.csi_presence:
            d.text((12, 135), "HUMAN PRESENCE LATCHED (15s hold)", fill=RED, font=self.f_sm)
        elif st.sentry_state == 10:
            d.text((12, 135), "Perimeter armed & quiet — monitoring motion...", fill=EMERALD, font=self.f_sm)
        else:
            d.text((12, 135), "Press Enter to ARM 5s countdown tripwire", fill=MUTED, font=self.f_sm)

    # ── Page 4: FOXHUNT & CAM DETECTOR ────────────────────────────────────────
    def _draw_foxhunt(self, d: ImageDraw.ImageDraw, st: GhostWatchState, cursor: int, opsec=None) -> None:
        from gw_opsec import mask_mac, mask_name
        # Top Geiger Meter Card
        d.rounded_rectangle([6, 21, 314, 71], radius=5, fill=PANEL, outline=CYAN if st.fox_active else BORDER)
        snd_lbl, snd_col = ("SND", EMERALD) if st.geiger_audio else ("MUT", MUTED)
        self._pill(d, 276, 25, snd_lbl, BG if st.geiger_audio else TEXT, snd_col, self.f_xs, pad_x=5, h=13)

        if st.fox_active:
            lbl = self._clip(mask_name(st.fox_label or "TARGET", st.privacy_mode), 12)
            fmac = mask_mac(st.fox_mac, st.privacy_mode)
            d.text((12, 25), f"LOCK: {lbl} ({fmac})", fill=CYAN, font=self.f_sm_b)
            rcol = RED if st.fox_rssi >= -50 else (AMBER if st.fox_rssi >= -68 else EMERALD)
            d.text((12, 39), f"{st.fox_rssi:4d} dBm", fill=rcol, font=self.f_md)
            d.text((92, 41), f"PK:{st.fox_peak:4d}  PPS:{st.fox_pps:2d}", fill=TEXT, font=self.f_mono)
            # Geiger gradient bar (24 crisp uniform segments)
            bx0, by0, bx1, by1 = 12, 57, 308, 66
            d.rounded_rectangle([bx0, by0, bx1, by1], radius=3, fill=BG)
            frac = max(0.0, min(1.0, (st.fox_rssi + 95) / 65.0))
            segs = 24
            lit = int(round(frac * segs))
            for s in range(segs):
                sx0 = bx0 + 3 + s * 12
                sx1 = sx0 + 9
                if s < lit:
                    scol = EMERALD if s < 10 else (AMBER if s < 17 else RED)
                else:
                    scol = (22, 32, 48)
                d.rectangle([sx0, by0 + 2, sx1, by1 - 2], fill=scol)
            # Peak tick
            pfrac = max(0.0, min(1.0, (st.fox_peak + 95) / 65.0))
            px = int(bx0 + pfrac * (bx1 - bx0))
            d.line([px, by0 - 1, px, by1 + 1], fill=WHITE, width=2)
        else:
            d.text((12, 26), "FOXHUNT STANDBY — Select target + Enter", fill=TEXT, font=self.f_sm_b)
            d.text(
                (12, 42),
                f"Cam Suspects: {st.cam_suspects}   Top Score: {st.top_cam_score}%",
                fill=AMBER if st.cam_suspects else MUTED,
                font=self.f_mono,
            )
            d.rounded_rectangle([12, 57, 308, 66], radius=3, fill=BG)

        # Scrollable Emitter / Camera Suspect List (4 rows)
        d.rounded_rectangle([6, 75, 314, 153], radius=5, fill=PANEL, outline=BORDER)
        items = st.emitters
        if not items:
            d.text((18, 106), "Scanning 2.4 GHz Wi-Fi & BLE emitters...", fill=MUTED, font=self.f_sm)
            return

        cursor = max(0, min(len(items) - 1, cursor))
        start = max(0, min(cursor - 1, max(0, len(items) - 4)))
        for row_i, em in enumerate(items[start : start + 4]):
            idx = start + row_i
            ry = 79 + row_i * 18
            sel = idx == cursor
            if sel:
                d.rounded_rectangle([9, ry, 311, ry + 16], radius=3, fill=PANEL_HI, outline=CYAN)
            p_bg = CYAN if em.proto == "WiFi" else PURPLE
            self._pill(d, 12, ry + 2, em.proto[0], BG, p_bg, self.f_xs, pad_x=3, h=12)
            is_w = opsec.is_watched(em.mac) if opsec else False
            is_i = opsec.is_ignored(em.mac) if opsec else False
            d.text((31, ry + 2), self._clip(mask_name(em.label, st.privacy_mode), 14),
                   fill=MUTED if is_i else (WHITE if sel else TEXT), font=self.f_sm)
            if is_w:
                self._pill(d, 148, ry + 2, "WTCH", BG, AMBER, self.f_xs, pad_x=4, h=12)
            elif is_i:
                self._pill(d, 148, ry + 2, "IGN", WHITE, BORDER, self.f_xs, pad_x=4, h=12)
            elif em.cam_score >= 35:
                ccol = RED if em.cam_score >= 55 else AMBER
                self._pill(d, 148, ry + 2, f"CAM {em.cam_score}", WHITE if em.cam_score >= 55 else BG, ccol, self.f_xs, pad_x=4, h=12)
            else:
                d.text((148, ry + 3), mask_mac(em.mac, st.privacy_mode)[-8:], fill=MUTED, font=self.f_mono)
            d.text((220, ry + 3), f"C{em.channel:02d}", fill=MUTED, font=self.f_mono)
            rcol = EMERALD if em.rssi >= -60 else (AMBER if em.rssi >= -78 else MUTED)
            d.text((254, ry + 3), f"{em.rssi:4d}dB", fill=rcol, font=self.f_mono_b)

    # ── Page 5: DRONES & RF SHADOW ────────────────────────────────────────────
    def _draw_drones_shadow(self, d: ImageDraw.ImageDraw, st: GhostWatchState, cursor: int) -> None:
        # Top Card: Drone Remote ID
        d.rounded_rectangle([6, 21, 314, 83], radius=5, fill=PANEL, outline=ORANGE if st.drones else BORDER)
        d.text((12, 24), f"DRONE REMOTE ID ({len(st.drones)})", fill=ORANGE if st.drones else CYAN, font=self.f_sm_b)
        if not st.drones:
            d.text((12, 44), "No ASTM F3411 Drone RID beacons detected.", fill=MUTED, font=self.f_sm)
            d.text((12, 60), "Press S to test Drone Sim, or attach Ghost Board.", fill=MUTED, font=self.f_xs)
        else:
            for i, dr in enumerate(st.drones[:2]):
                yy = 40 + i * 20
                d.text((12, yy), self._clip(dr.uas_id, 18), fill=WHITE, font=self.f_mono_b)
                dist_s = f"{int(dr.dist_m)}m" if dr.dist_m >= 0 else "?"
                d.text((160, yy), f"D:{dist_s} AGL:{int(dr.agl_m)}m {dr.rssi}dB", fill=AMBER, font=self.f_mono)

        # Bottom Card: RF Shadow Trackers
        d.rounded_rectangle([6, 88, 314, 153], radius=5, fill=PANEL, outline=RED if st.shadow_cnt else BORDER)
        d.text((12, 91), f"RF SHADOW TRACKERS ({len(st.shadows)})", fill=PURPLE, font=self.f_sm_b)
        if not st.shadows:
            d.text((12, 112), "No persistent AirTag / Tile / SmartTag shadows.", fill=MUTED, font=self.f_sm)
            d.text((12, 128), "Background BLE scan monitors nearby beacons.", fill=MUTED, font=self.f_xs)
        else:
            cursor = max(0, min(len(st.shadows) - 1, cursor))
            start = max(0, min(cursor, max(0, len(st.shadows) - 2)))
            for row_i, sh in enumerate(st.shadows[start : start + 2]):
                idx = start + row_i
                ry = 109 + row_i * 20
                sel = idx == cursor
                if sel:
                    d.rounded_rectangle([10, ry, 310, ry + 18], radius=3, fill=PANEL_HI, outline=CYAN)
                scol = RED if sh.score >= 60 else AMBER
                self._pill(d, 14, ry + 2, f"{sh.score:2d}%", WHITE if sh.score >= 60 else BG, scol, self.f_xs, pad_x=4, h=13)
                d.text((54, ry + 3), self._clip(sh.kind, 10), fill=WHITE if sel else TEXT, font=self.f_sm_b)
                d.text((134, ry + 3), sh.mac[-11:], fill=MUTED, font=self.f_mono)
                d.text((230, ry + 3), f"x{sh.seen:<2d} {sh.rssi:4d}dB", fill=CYAN, font=self.f_mono)

    # ── Page 6: CONTROL ───────────────────────────────────────────────────────
    def _draw_control(self, d: ImageDraw.ImageDraw, st: GhostWatchState, cursor: int, opsec=None) -> None:
        d.rounded_rectangle([6, 21, 314, 153], radius=5, fill=PANEL, outline=BORDER)

        sentry_txt = "ARMED" if st.sentry_state >= 10 else ("ARMING" if st.sentry_state > 0 else "DISARMED")
        pin_on = opsec.pin_enabled if opsec else False
        dur_on = opsec.duress_enabled if opsec else False
        vals = {
            "sim": st.sim_mode.upper(),
            "zone": f"SAVED {st.zone_saved_cnt}/8",
            "sentry": sentry_txt,
            "geiger": "ON" if st.geiger_audio else "MUTED",
            "privacy": "MASKED" if st.privacy_mode else "OFF",
            "wigle": "EXPORT",
            "pin": "LOCKED" if pin_on else "SET",
            "duress": "ARMED" if dur_on else "SET",
            "ap": ("ON" if st.ap_on else "OFF") if st.board_connected else "C6 ONLY",
            "led": st.led_mode.upper() if st.board_connected else "C6 ONLY",
            "rebase": "EXECUTE",
            "quit": "EXIT APP",
        }

        cursor = max(0, min(len(CONTROL_ITEMS) - 1, cursor))
        visible = 6
        start = max(0, min(cursor - 2, len(CONTROL_ITEMS) - visible))
        for row_i, (key, title) in enumerate(CONTROL_ITEMS[start : start + visible]):
            idx = start + row_i
            ry = 25 + row_i * 21
            sel = idx == cursor
            if sel:
                d.rounded_rectangle([10, ry, 310, ry + 19], radius=4, fill=PANEL_HI, outline=CYAN)
            d.text((16, ry + 3), title, fill=WHITE if sel else TEXT, font=self.f_sm_b if sel else self.f_sm)

            vtxt = vals[key]
            vcol = RED if key == "quit" else (EMERALD if vtxt in ("ON", "ARMED") else (AMBER if key == "sim" and st.sim_mode != "off" else CYAN))
            if vtxt == "C6 ONLY":
                vcol = MUTED
            bbox = d.textbbox((0, 0), vtxt, font=self.f_mono_b)
            tw = bbox[2] - bbox[0]
            d.text((302 - tw, ry + 4), vtxt, fill=vcol, font=self.f_mono_b)

    # ── Hidden Konami-Code TSCM Vault & Orbic Rayhunter UI ────────────────────
    def render_vault_unlock(self, frame: int) -> Image.Image:
        rng = random.Random(0xDEAD0000 + frame * 31337)
        img = Image.new("RGB", (W, H), (6, 10, 18))
        d = ImageDraw.Draw(img)
        d.rounded_rectangle([2, 2, W - 3, H - 3], radius=5, outline=RED)
        spr_a = self._spr.get("anubis")
        spr_g = self._spr.get("ghost")
        if spr_a and spr_g:
            a, b = (spr_a, spr_g) if (frame & 1) else (spr_g, spr_a)
            self._glitch_blit(img, a, b, 0.45, (W - 128) // 2, 14, 16, 7, rng)
        for k in range(7):
            gy = rng.randint(8, H - 10)
            gw = rng.randint(35, 160)
            gx = rng.randint(4, W - gw - 4)
            d.line([gx, gy, gx + gw, gy], fill=RED if (k & 1) else PURPLE, width=2)
        d.rounded_rectangle([42, 54, W - 42, 114], radius=6, fill=(18, 8, 16), outline=RED)
        d.text((78, 64), "// TSCM VAULT //", fill=RED, font=self.f_lg)
        d.text((92, 88), "ACCESS GRANTED", fill=EMERALD, font=self.f_md)
        return img

    def render_vault(
        self,
        st: GhostWatchState,
        vs,
        tool: int,
        cursor: int,
        toast: str = "",
    ) -> Image.Image:
        img = Image.new("RGB", (W, H), (6, 10, 18))
        d = ImageDraw.Draw(img)

        titles = ("TSCM SUITE", "TSCM WATCHLIST", "ROOM BUG SWEEP", "EVIL-TWIN IDS", "ORBIC RAYHUNTER")
        t_lbl = titles[tool] if 0 <= tool < len(titles) else "TSCM SUITE"
        d.rectangle([0, 0, W, 17], fill=(28, 10, 18))
        d.line([0, 17, W, 17], fill=RED, width=1)
        self._pill(d, 4, 2, "VAULT", WHITE, RED, self.f_xs, pad_x=5, h=13)
        d.text((54, 2), t_lbl, fill=WHITE, font=self.f_sm_b)
        rh_col = RED if vs.rayhunter.warnings > 0 else (EMERALD if vs.rayhunter.connected else MUTED)
        d.text((W - 76, 3), f"RH:{vs.rayhunter.severity[:6]}", fill=rh_col, font=self.f_xs)

        if tool == 0:
            d.rounded_rectangle([6, 21, 314, 152], radius=5, fill=PANEL, outline=RED)
            rows = [
                ("TSCM Watchlist (ALPR/Cam)", f"HITS:{len(vs.tscm_hits)}", AMBER if vs.tscm_hits else MUTED),
                ("Room Bug Sweep Delta", "LOCKED" if vs.room_locked else "OPEN", EMERALD if vs.room_locked else AMBER),
                ("Evil-Twin AP Clone IDS", f"CLONES:{len(vs.evil_twins)}", RED if vs.evil_twins else EMERALD),
                ("Orbic / Rayhunter IMSI", vs.rayhunter.severity, rh_col),
                ("OPSEC Blackout Mode", "STEALTH", RED),
            ]
            cursor = max(0, min(len(rows) - 1, cursor))
            for idx, (label, val, vc) in enumerate(rows):
                ry = 26 + idx * 24
                sel = idx == cursor
                if sel:
                    d.rounded_rectangle([10, ry, 310, ry + 21], radius=4, fill=(46, 18, 32), outline=RED)
                d.text((16, ry + 4), label, fill=WHITE if sel else TEXT, font=self.f_sm_b if sel else self.f_sm)
                bb = d.textbbox((0, 0), val, font=self.f_mono_b)
                d.text((302 - (bb[2] - bb[0]), ry + 5), val, fill=vc, font=self.f_mono_b)
            hint = "Up/Dn:Sel  Ent:Open  Esc:Exit Vault"
        elif tool in (1, 2):
            is_sweep = (tool == 2)
            hits = vs.sweep_hits if is_sweep else vs.tscm_hits
            d.rounded_rectangle([6, 21, 314, 43], radius=4, fill=PANEL, outline=EMERALD if (is_sweep and vs.room_locked) else BORDER)
            if is_sweep:
                hdr = f"LOCKED ({vs.room_base_cnt} base) | Anomalies: {len(hits)}" if vs.room_locked else "Press R to LOCK room RF baseline"
                d.text((12, 26), hdr, fill=RED if (vs.room_locked and hits) else AMBER, font=self.f_sm_b)
            else:
                d.text((12, 26), f"ALPR / Bodycam / Cams / Trackers: {len(hits)}", fill=AMBER if hits else CYAN, font=self.f_sm_b)

            d.rounded_rectangle([6, 47, 314, 152], radius=5, fill=PANEL, outline=BORDER)
            if not hits:
                d.text((18, 92), "Clean — no signatures flagged" if not is_sweep else "Room clean (no NEW/HOT RF)", fill=EMERALD, font=self.f_sm_b)
            else:
                cursor = max(0, min(len(hits) - 1, cursor))
                start = max(0, min(cursor - 1, max(0, len(hits) - 4)))
                for r, h in enumerate(hits[start : start + 4]):
                    idx = start + r
                    ry = 52 + r * 24
                    sel = idx == cursor
                    if sel:
                        d.rounded_rectangle([10, ry, 310, ry + 21], radius=4, fill=(46, 18, 32), outline=RED)
                    from gw_opsec import mask_name
                    tbg = RED if (getattr(h, "conf", 2) == 3 or h.tag in ("NEW", "HOT")) else (BORDER if getattr(h, "conf", 2) == 1 else AMBER)
                    cch = "" if is_sweep else ("!" if getattr(h, "conf", 2) == 3 else ("+" if getattr(h, "conf", 2) == 2 else "?"))
                    self._pill(d, 14, ry + 4, f"{h.tag}{cch}", WHITE if tbg != AMBER else BG, tbg, self.f_xs, pad_x=4, h=13)
                    d.text((82, ry + 4), self._clip(mask_name(h.label, st.privacy_mode), 14), fill=WHITE if sel else TEXT, font=self.f_sm_b)
                    d.text((246, ry + 5), f"{h.rssi:4d}dB", fill=CYAN, font=self.f_mono_b)
            hint = "R:LockRoom  Ent:Foxhunt  Esc:Vault" if is_sweep else "Up/Dn:Sel  Ent:Foxhunt  Esc:Vault"
        elif tool == 3:
            d.rounded_rectangle([6, 21, 314, 152], radius=5, fill=PANEL, outline=RED if vs.evil_twins else EMERALD)
            d.text((14, 27), f"EVIL-TWIN CLONE DETECTOR ({len(vs.evil_twins)})", fill=RED if vs.evil_twins else EMERALD, font=self.f_sm_b)
            if not vs.evil_twins:
                d.text((14, 58), "No duplicate-SSID OUI mismatches detected.", fill=EMERALD, font=self.f_sm)
                d.text((14, 78), "Passively watching beacons for spoofed APs.", fill=MUTED, font=self.f_xs)
            else:
                for i, (ssid, o1, o2) in enumerate(vs.evil_twins[:4]):
                    ry = 48 + i * 24
                    d.text((14, ry), self._clip(ssid, 16), fill=RED, font=self.f_sm_b)
                    d.text((148, ry + 1), f"{o1} vs {o2}", fill=AMBER, font=self.f_mono)
            hint = "C:Clear Clones  Esc:Vault Menu"
        else:
            rh = vs.rayhunter
            d.rounded_rectangle([6, 21, 314, 152], radius=5, fill=PANEL, outline=rh_col)
            self._pill(d, 14, 28, f"ORBIC RAYHUNTER: {rh.severity}", WHITE if rh.severity == "HIGH" else BG, rh_col, self.f_sm_b, pad_x=6, h=16)
            d.text((14, 54), f"Endpoint: {rh.url}", fill=CYAN, font=self.f_mono)
            d.text((14, 72), self._clip(rh.detail, 42), fill=WHITE, font=self.f_sm_b)
            d.text((14, 94), f"Cellular Alerts: {rh.warnings}   Recording: {'YES' if rh.recording else 'NO'}", fill=RED if rh.warnings else TEXT, font=self.f_mono)
            d.text((14, 118), "Plug a Rayhunter Orbic RC400L into USB-A (Host)", fill=MUTED, font=self.f_xs)
            d.text((14, 132), "or set GHOSTWATCH_RAYHUNTER_URL=http://ip:8080", fill=MUTED, font=self.f_xs)
            hint = "Auto-polls every 4s  Esc:Vault Menu"

        d.rectangle([0, 156, W, H], fill=(24, 10, 18))
        d.line([0, 156, W, 156], fill=RED, width=1)
        if toast:
            d.text((6, 158), self._clip(toast, 52), fill=AMBER, font=self.f_xs)
        else:
            d.text((6, 158), hint, fill=MUTED, font=self.f_xs)
        return img

    def render_pin_screen(self, mode: str, digits_entered: int, err_msg: str = "") -> Image.Image:
        img = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(img)
        is_dur = (mode == "set_duress")
        accent = RED if is_dur else CYAN
        title = (
            "GHOSTWATCH LOCKED"
            if mode == "lock"
            else ("SET SILENT DURESS PIN" if is_dur else "SET BOOT SECURITY PIN")
        )
        sub = (
            "Enter 4-digit unlock PIN:"
            if mode == "lock"
            else ("4-digit silent wipe PIN:" if is_dur else "Enter new 4-digit PIN:")
        )

        d.rectangle([0, 0, W, 18], fill=BAR_BG)
        d.line([0, 18, W, 18], fill=accent, width=1)
        d.text((8, 3), title, fill=accent, font=self.f_sm_b)

        d.rounded_rectangle([18, 28, W - 18, 140], radius=6, fill=PANEL, outline=accent)
        d.text((30, 38), sub, fill=TEXT, font=self.f_sm_b)

        for i in range(4):
            bx = 58 + i * 54
            filled = i < digits_entered
            d.rounded_rectangle(
                [bx, 62, bx + 40, 102],
                radius=5,
                fill=PANEL_HI if filled else BG,
                outline=accent if filled else BORDER,
                width=2 if filled else 1,
            )
            if filled:
                d.ellipse([bx + 14, 76, bx + 26, 88], fill=accent)

        if err_msg:
            d.text((30, 114), err_msg, fill=RED, font=self.f_sm_b)
        else:
            d.text((30, 114), "Type 4 digits (0-9) on keyboard", fill=MUTED, font=self.f_xs)

        d.rectangle([0, 154, W, H], fill=BAR_BG)
        d.line([0, 154, W, 154], fill=BORDER, width=1)
        hint = "0-9:Digit  Bksp:Del" if mode == "lock" else "0-9:Digit  Bksp:Del  Esc:Cancel"
        d.text((8, 157), hint, fill=MUTED, font=self.f_xs)
        return img
