#!/usr/bin/env python3
"""GhostWatch — Cardputer Zero Hybrid App (Standalone + ESP32-C6 Ghost Board).

Runs natively on the M5Stack Cardputer Zero (Raspberry Pi CM0 / ARM64 Linux)
rendering directly to the 320x170 ST7789V framebuffer (/dev/fb0) with TCA8418
evdev keyboard input and 1W ALSA speaker Geiger audio.

Usage:
  python3 ghostwatch_cz.py                  # Run live on Cardputer Zero (/dev/fb0)
  python3 ghostwatch_cz.py --preview        # Run interactive desktop preview (Tkinter)
  python3 ghostwatch_cz.py --screenshots D  # Render 320x170 App Store PNGs into D/
"""

from __future__ import annotations

import argparse
import glob
import mmap
import os
import select
import signal
import struct
import sys
import threading
import time
from pathlib import Path
from typing import List, Optional

from gw_engine import (
    DroneTrack,
    EmitterItem,
    GhostWatchState,
    SIM_MODES,
    ShadowSuspect,
    StandaloneEngine,
)
from gw_opsec import OpsecStore
from gw_sources import GhostBoardLink, LinuxGpsReader, LinuxRfScanner, SpeakerGeiger
from gw_ui import CONTROL_ITEMS, GhostWatchUI, H, W, image_to_rgb565
from gw_vault import VaultEngine

# Linux input_event struct on 64-bit ARM64 / x86_64: (tv_sec, tv_usec, type, code, value)
EV_FORMAT = "llHHi"
EV_SIZE = struct.calcsize(EV_FORMAT)
EV_KEY = 1

KEY_MAP = {
    1: "ESC",      # ESC
    2: "TAB_0",    # 1
    3: "TAB_1",    # 2
    4: "TAB_2",    # 3
    5: "TAB_3",    # 4
    6: "TAB_4",    # 5
    7: "TAB_5",    # 6
    8: "TAB_6",    # 7
    9: "DIGIT_8",  # 8
    10: "DIGIT_9", # 9
    11: "DIGIT_0", # 0
    14: "BACKSPACE",
    15: "NEXT",    # TAB
    16: "QUIT",    # Q
    17: "WATCH",   # W
    19: "RECAL",   # R
    23: "IGNORE",  # I
    25: "PRIVACY", # P
    28: "ENTER",   # ENTER
    30: "KEY_A",   # A (Konami)
    31: "SIM",     # S
    35: "PREV",    # H
    36: "DOWN",    # J
    37: "UP",      # K
    38: "NEXT",    # L
    44: "ZONE",    # Z
    45: "STOP",    # X
    46: "CLEAR",   # C
    47: "VIEW",    # V (CSI Graph/Scope)
    48: "KEY_B",   # B (Konami)
    50: "MUTE",    # M
    51: "PREV",    # , (<)
    52: "NEXT",    # . (>)
    57: "ENTER",   # SPACE
    103: "UP",     # UP
    105: "PREV",   # LEFT
    106: "NEXT",   # RIGHT
    108: "DOWN",   # DOWN
}


class FramebufferDisplay:
    """Direct RGB565 writer for Cardputer Zero /dev/fb0 (320x170)."""

    def __init__(self, fb_path: str = "/dev/fb0"):
        self.fb_path = fb_path
        self.fd: Optional[int] = None
        self.mm: Optional[mmap.mmap] = None
        self.size = W * H * 2

    def open(self) -> bool:
        try:
            self.fd = os.open(self.fb_path, os.O_RDWR)
            self.mm = mmap.mmap(self.fd, self.size, mmap.MAP_SHARED, mmap.PROT_WRITE | mmap.PROT_READ)
            return True
        except OSError:
            self.close()
            return False

    def push(self, img) -> None:
        if self.mm is None:
            return
        buf = image_to_rgb565(img)
        self.mm.seek(0)
        self.mm.write(buf[: self.size])

    def close(self) -> None:
        if self.mm is not None:
            try:
                self.mm.close()
            except Exception:
                pass
            self.mm = None
        if self.fd is not None:
            try:
                os.close(self.fd)
            except Exception:
                pass
            self.fd = None


class EvdevKeyboard:
    """Non-blocking Linux evdev reader covering Cardputer Zero's TCA8418 keyboard."""

    def __init__(self):
        self.fds: List[int] = []

    def open(self) -> None:
        if os.name != "posix":
            return
        for dev in sorted(glob.glob("/dev/input/event*")):
            try:
                fd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
                self.fds.append(fd)
            except OSError:
                continue

    def poll_actions(self) -> List[str]:
        actions: List[str] = []
        if not self.fds:
            return actions
        try:
            ready, _, _ = select.select(self.fds, [], [], 0)
        except Exception:
            return actions
        for fd in ready:
            while True:
                try:
                    data = os.read(fd, EV_SIZE)
                    if len(data) < EV_SIZE:
                        break
                    _, _, ev_type, code, value = struct.unpack(EV_FORMAT, data)
                    if ev_type == EV_KEY and value in (1, 2):  # press or repeat
                        act = KEY_MAP.get(code)
                        if act:
                            actions.append(act)
                except BlockingIOError:
                    break
                except OSError:
                    break
        return actions

    def close(self) -> None:
        for fd in self.fds:
            try:
                os.close(fd)
            except Exception:
                pass
        self.fds.clear()


class GhostWatchApp:
    """Orchestrates state, hardware sources, input actions, and UI rendering."""

    def __init__(self):
        self.lock = threading.RLock()
        self.state = GhostWatchState()
        self.engine = StandaloneEngine()
        self.ui = GhostWatchUI()
        self.geiger = SpeakerGeiger()
        self.board = GhostBoardLink(self.state, self.lock)
        self.rf_scan = LinuxRfScanner()
        self.gps = LinuxGpsReader(skip_port_fn=lambda: self.state.board_port if self.state.board_connected else "")
        self.vault = VaultEngine(self.lock)
        self.opsec = OpsecStore()

        self.pin_mode: Optional[str] = "lock" if self.opsec.pin_enabled else None
        self.pin_buf: str = ""
        self.pin_err: str = ""

        self.page = 0
        self.fox_cursor = 0
        self.shadow_cursor = 0
        self.ctrl_cursor = 0
        self.in_vault = False
        self.vault_tool = 0
        self.vault_cursor = 0
        self.vault_unlock_frames = 0
        self._konami_buf: List[str] = []
        self._konami_seq = ["UP", "UP", "DOWN", "DOWN", "PREV", "NEXT", "PREV", "NEXT", "KEY_B", "KEY_A"]
        self.toast = ""
        self.toast_until = 0.0
        self.running = True
        self._last_step = 0.0

    def set_toast(self, msg: str, dur: float = 2.5) -> None:
        self.toast = msg
        self.toast_until = time.monotonic() + dur

    def start_sources(self) -> None:
        self.board.start()
        self.rf_scan.start()
        self.gps.start()
        self.vault.start()

    def stop_sources(self) -> None:
        self.board.stop()
        self.rf_scan.stop()
        self.gps.stop()
        self.vault.stop()

    def tick(self) -> None:
        now = time.monotonic()
        with self.lock:
            connected = self.state.board_connected
            if (now - self._last_step) >= 1.0:
                self._last_step = now
                wifi, ble = self.rf_scan.snapshot()
                if not connected:
                    gps_snap = self.gps.snapshot()
                    if gps_snap and gps_snap.get("port"):
                        self.state.gps_port = gps_snap["port"]
                    else:
                        self.state.gps_port = ""
                    alert = self.engine.step_1hz(self.state, wifi, ble, gps_snap)
                    if alert:
                        self.set_toast("ALERT: Threat / Perimeter breach detected!", 4.0)
                elif wifi or ble:
                    # Keep emitter list fresh in Ghost Board mode so Foxhunt locks any local MAC
                    merged = list(wifi) + list(ble)
                    merged.sort(key=lambda x: (x.cam_score, x.rssi), reverse=True)
                    self.state.emitters = merged[:24]
                # Watchlist alert evaluation
                prev_w = self.state.watch_hit
                self.state.watch_hit = False
                self.state.watch_hit_label = ""
                for em in self.state.emitters:
                    if self.opsec.is_watched(em.mac):
                        self.state.watch_hit = True
                        self.state.watch_hit_label = em.label
                        break
                if self.state.watch_hit and not prev_w:
                    self.set_toast(f"WATCH HIT: {self.state.watch_hit_label}", 3.5)
                if self.in_vault:
                    self.vault.update(self.state, is_ignored_fn=self.opsec.is_ignored)

            self.geiger.maybe_click(
                self.state.geiger_audio,
                self.state.fox_active,
                self.state.fox_rssi,
            )

    def _handle_pin_action(self, act: str) -> None:
        digit_map = {
            "TAB_0": "1", "TAB_1": "2", "TAB_2": "3", "TAB_3": "4",
            "TAB_4": "5", "TAB_5": "6", "TAB_6": "7",
            "DIGIT_8": "8", "DIGIT_9": "9", "DIGIT_0": "0",
        }
        if act in digit_map:
            self.pin_err = ""
            if len(self.pin_buf) < 4:
                self.pin_buf += digit_map[act]
            if len(self.pin_buf) == 4:
                if self.pin_mode == "lock":
                    res = self.opsec.check_pin(self.pin_buf)
                    if res == "OK":
                        self.pin_mode = None
                        self.pin_buf = ""
                    elif res in ("DURESS", "AUTOWIPE"):
                        # Silent wipe: reload wiped zones & clear volatile state seamlessly
                        self.engine.zone_store.load()
                        self.state.zone_saved_cnt = len(self.engine.zone_store.zones)
                        self.state.zone_name = ""
                        self.engine.clear_breaches(self.state)
                        self.vault.clear()
                        self.pin_mode = None
                        self.pin_buf = ""
                    else:
                        self.pin_err = f"Wrong PIN ({self.opsec.wrong_attempts}/10)"
                        self.pin_buf = ""
                elif self.pin_mode == "set_pin":
                    self.opsec.set_pin(self.pin_buf)
                    self.pin_mode = None
                    self.pin_buf = ""
                    self.set_toast("Boot Security PIN ENABLED")
                elif self.pin_mode == "set_duress":
                    self.opsec.set_duress_pin(self.pin_buf)
                    self.pin_mode = None
                    self.pin_buf = ""
                    self.set_toast("Duress PIN ARMED (silent wipe)")
        elif act == "BACKSPACE" and self.pin_buf:
            self.pin_buf = self.pin_buf[:-1]
        elif act == "ESC" and self.pin_mode != "lock":
            self.pin_mode = None
            self.pin_buf = ""
            self.set_toast("PIN setup cancelled")

    def handle_action(self, act: str) -> None:
        if self.pin_mode is not None:
            self._handle_pin_action(act)
            return
        if self.in_vault:
            self._handle_vault_action(act)
            return

        # Classic Konami Code (Up Up Down Down Left Right Left Right B A) unlocks TSCM Vault
        self._konami_buf.append(act)
        if len(self._konami_buf) > 10:
            self._konami_buf = self._konami_buf[-10:]
        if self._konami_buf == self._konami_seq:
            self._konami_buf.clear()
            self.in_vault = True
            self.vault.state.active = True
            self.vault.state.blackout = False
            self.vault_tool = 0
            self.vault_cursor = 0
            self.vault_unlock_frames = 26
            self.set_toast("TSCM Vault unlocked (Konami)", 2500)
            return

        if act in ("QUIT", "ESC"):
            self.running = False
            return
        if act.startswith("TAB_"):
            self.page = int(act.split("_")[1])
            return
        if act == "NEXT":
            self.page = (self.page + 1) % 7
            return
        if act == "PREV":
            self.page = (self.page - 1) % 7
            return

        with self.lock:
            st = self.state
            if act == "MUTE":
                st.geiger_audio = not st.geiger_audio
                self.set_toast(f"Geiger speaker: {'ON' if st.geiger_audio else 'MUTED'}")
                return
            if act == "PRIVACY":
                st.privacy_mode = not st.privacy_mode
                self.set_toast("Privacy Mode: MAC/SSID MASKED" if st.privacy_mode else "Privacy Mode: OFF")
                return
            if act == "VIEW" and self.page == 3:
                st.csi_view = (st.csi_view + 1) % 2
                self.set_toast("CSI View: 4-Path SCOPE" if st.csi_view == 1 else "CSI View: GRAPH")
                return
            if act == "WATCH" and self.page == 4 and st.emitters:
                em = st.emitters[max(0, min(len(st.emitters) - 1, self.fox_cursor))]
                added = self.opsec.toggle_watch(em.mac)
                self.set_toast("Added to WATCH list!" if added else "Removed from WATCH list")
                return
            if act == "IGNORE" and self.page == 4 and st.emitters:
                em = st.emitters[max(0, min(len(st.emitters) - 1, self.fox_cursor))]
                added = self.opsec.toggle_ignore(em.mac)
                self.set_toast("Added to IGNORE list" if added else "Removed from IGNORE list")
                return
            if act == "SIM":
                self._cycle_sim(st)
                return
            if act == "ZONE":
                self._save_zone(st)
                return
            if act == "STOP":
                self._stop_foxhunt(st)
                return
            if act == "CLEAR" and self.page == 3:
                if st.board_connected:
                    self.board.send_cmd("CMD:SENTRY:CLEAR")
                self.engine.clear_breaches(st)
                self.set_toast("Sentry breach log cleared")
                return
            if act == "RECAL":
                if self.page == 3:
                    if st.board_connected:
                        self.board.send_cmd("CMD:CSI_RECAL")
                    self.engine.recalibrate_motion()
                    self.set_toast("Motion baseline recalibrated")
                else:
                    if st.board_connected:
                        self.board.send_cmd("CMD:REBASE")
                    self.engine.reset_baseline()
                    self.set_toast("RF / GNSS baseline reset")
                return

            # Page-specific navigation & actions
            if self.page == 2 and act == "ENTER":
                self._save_zone(st)
            elif self.page == 3 and act == "ENTER":
                self._toggle_sentry(st)
            elif self.page == 4:
                n = len(st.emitters)
                if act == "UP" and n:
                    self.fox_cursor = (self.fox_cursor - 1) % n
                elif act == "DOWN" and n:
                    self.fox_cursor = (self.fox_cursor + 1) % n
                elif act == "ENTER":
                    if st.board_connected and not st.emitters:
                        self.board.send_cmd("CMD:FOX:NEXT")
                        self.set_toast("Ghost Board: cycling Foxhunt target")
                    elif n:
                        self.fox_cursor = max(0, min(n - 1, self.fox_cursor))
                        em = st.emitters[self.fox_cursor]
                        self._lock_foxhunt(st, em.mac, em.label, em.rssi)
            elif self.page == 5:
                n = len(st.shadows)
                if act == "UP" and n:
                    self.shadow_cursor = (self.shadow_cursor - 1) % n
                elif act == "DOWN" and n:
                    self.shadow_cursor = (self.shadow_cursor + 1) % n
                elif act == "ENTER" and n:
                    self.shadow_cursor = max(0, min(n - 1, self.shadow_cursor))
                    sh = st.shadows[self.shadow_cursor]
                    self._lock_foxhunt(st, sh.mac, sh.kind, sh.rssi)
                    self.page = 4
            elif self.page == 6:
                n = len(CONTROL_ITEMS)
                if act == "UP":
                    self.ctrl_cursor = (self.ctrl_cursor - 1) % n
                elif act == "DOWN":
                    self.ctrl_cursor = (self.ctrl_cursor + 1) % n
                elif act == "ENTER":
                    key = CONTROL_ITEMS[self.ctrl_cursor][0]
                    self._run_control(st, key)

    def _cycle_sim(self, st: GhostWatchState) -> None:
        idx = SIM_MODES.index(st.sim_mode) if st.sim_mode in SIM_MODES else 0
        nxt = SIM_MODES[(idx + 1) % len(SIM_MODES)]
        st.sim_mode = nxt
        self.engine.sim_tick = 0
        self.engine.reset_baseline()
        if st.board_connected:
            self.board.send_cmd(f"CMD:SIM:{nxt}")
        self.set_toast(f"Simulator mode: {nxt.upper()}")

    def _save_zone(self, st: GhostWatchState) -> None:
        if st.board_connected:
            self.board.send_cmd("CMD:ZONE:SAVE")
            self.set_toast("Saved RF Zone on Ghost Board")
            return
        anchors = [e.mac for e in st.emitters if e.rssi >= -90]
        saved = self.engine.zone_store.save_zone(anchors, has_gps=st.has_fix, lat=st.lat, lon=st.lon)
        if saved:
            st.zone_saved_cnt = len(self.engine.zone_store.zones)
            self.set_toast(f"Saved RF Zone '{saved}' ({len(anchors)} anchors)")
        else:
            self.set_toast("Need >= 2 nearby RF anchors to save zone")

    def _toggle_sentry(self, st: GhostWatchState) -> None:
        if st.board_connected:
            self.board.send_cmd("CMD:SENTRY:TOGGLE")
            self.set_toast("Toggled Ghost Board CSI Sentry")
        else:
            self.engine.toggle_sentry()
            self.set_toast("CSI Sentry ARMING (5s)..." if self.engine.sentry_armed else "CSI Sentry DISARMED")

    def _lock_foxhunt(self, st: GhostWatchState, mac: str, label: str, rssi: int) -> None:
        st.fox_active = True
        st.fox_mac = mac
        st.fox_label = label
        st.fox_rssi = rssi
        st.fox_peak = rssi
        if st.board_connected:
            self.board.send_cmd(f"CMD:FOX:MAC:{mac}")
        self.set_toast(f"Foxhunt locked: {label} ({mac[-8:]})")

    def _stop_foxhunt(self, st: GhostWatchState) -> None:
        st.fox_active = False
        if st.board_connected:
            self.board.send_cmd("CMD:FOX:OFF")
        self.set_toast("Foxhunt stopped")

    def _run_control(self, st: GhostWatchState, key: str) -> None:
        if key == "sim":
            self._cycle_sim(st)
        elif key == "zone":
            self._save_zone(st)
        elif key == "sentry":
            self._toggle_sentry(st)
        elif key == "geiger":
            st.geiger_audio = not st.geiger_audio
            self.set_toast(f"Geiger speaker: {'ON' if st.geiger_audio else 'MUTED'}")
        elif key == "privacy":
            st.privacy_mode = not st.privacy_mode
            self.set_toast("Privacy Mode: MASKED" if st.privacy_mode else "Privacy Mode: OFF")
        elif key == "wigle":
            p, cnt = self.opsec.export_wigle_csv(st)
            if p:
                self.set_toast(f"WiGLE CSV saved ({cnt} rows)", 3.0)
            else:
                self.set_toast("WiGLE CSV export failed", 2.5)
        elif key == "pin":
            if self.opsec.pin_enabled:
                self.opsec.clear_pins()
                self.set_toast("Security & Duress PINs cleared")
            else:
                self.pin_mode = "set_pin"
                self.pin_buf = ""
                self.pin_err = ""
        elif key == "duress":
            self.pin_mode = "set_duress"
            self.pin_buf = ""
            self.pin_err = ""
        elif key == "ap":
            if st.board_connected:
                st.ap_on = not st.ap_on
                self.board.send_cmd(f"CMD:AP:{'on' if st.ap_on else 'off'}")
                self.set_toast(f"Ghost Board SoftAP: {'ON' if st.ap_on else 'OFF'}")
            else:
                self.set_toast("Connect ESP32-C6 Ghost Board for SoftAP")
        elif key == "led":
            if st.board_connected:
                modes = ("normal", "stealth", "bright")
                nxt = modes[(modes.index(st.led_mode) + 1) % 3] if st.led_mode in modes else "normal"
                st.led_mode = nxt
                self.board.send_cmd(f"CMD:LED:{nxt}")
                self.set_toast(f"Ghost Board LED: {nxt.upper()}")
            else:
                self.set_toast("Connect ESP32-C6 Ghost Board for LED")
        elif key == "rebase":
            if st.board_connected:
                self.board.send_cmd("CMD:REBASE")
            self.engine.reset_baseline()
            self.set_toast("RF / GNSS baseline reset")
        elif key == "quit":
            self.running = False

    def _handle_vault_action(self, act: str) -> None:
        if self.vault.state.blackout:
            self.vault.state.blackout = False
            self.vault_tool = 0
            self.set_toast("OPSEC Blackout ended", 2000)
            return
        if act == "QUIT":
            self.running = False
            return
        if act.startswith("TAB_"):
            self.in_vault = False
            self.vault.state.active = False
            self.page = int(act.split("_")[1])
            return
        if act == "ESC":
            if self.vault_tool != 0:
                self.vault_tool = 0
                self.vault_cursor = 0
            else:
                self.in_vault = False
                self.vault.state.active = False
                self.set_toast("Returned to GhostWatch HUD", 1800)
            return
        with self.lock:
            if self.vault_tool == 0:
                if act == "UP":
                    self.vault_cursor = (self.vault_cursor - 1) % 5
                elif act == "DOWN":
                    self.vault_cursor = (self.vault_cursor + 1) % 5
                elif act == "ENTER":
                    if self.vault_cursor == 4:
                        self.vault.state.blackout = True
                        if self.state.board_connected:
                            self.board.send_cmd("CMD:LED:stealth")
                    else:
                        self.vault_tool = self.vault_cursor + 1
                        self.vault_cursor = 0
            elif act == "CLEAR":
                self.vault.clear()
                self.set_toast("Vault alerts cleared", 2000)
            elif act == "RECAL" and self.vault_tool == 2:
                cnt = self.vault.lock_room(self.state)
                self.set_toast(f"Room baseline LOCKED ({cnt} RF)", 2200)
            elif self.vault_tool in (1, 2):
                hits = self.vault.state.sweep_hits if self.vault_tool == 2 else self.vault.state.tscm_hits
                if act == "UP" and hits:
                    self.vault_cursor = (self.vault_cursor - 1) % len(hits)
                elif act == "DOWN" and hits:
                    self.vault_cursor = (self.vault_cursor + 1) % len(hits)
                elif act == "ENTER" and hits:
                    h = hits[min(self.vault_cursor, len(hits) - 1)]
                    self._lock_foxhunt(self.state, h.mac, h.label, h.rssi)
                    self.in_vault = False
                    self.vault.state.active = False
                    self.page = 4

    def render_frame(self):
        with self.lock:
            if self.pin_mode is not None:
                return self.ui.render_pin_screen(
                    self.pin_mode, len(self.pin_buf), self.pin_err
                )
            active_toast = self.toast if time.monotonic() < self.toast_until else ""
            if self.in_vault:
                if self.vault.state.blackout:
                    from PIL import Image
                    return Image.new("RGB", (W, H), (0, 0, 0))
                if self.vault_unlock_frames > 0:
                    self.vault_unlock_frames -= 1
                    return self.ui.render_vault_unlock(26 - self.vault_unlock_frames)
                return self.ui.render_vault(
                    self.state, self.vault.state, self.vault_tool, self.vault_cursor, toast=active_toast
                )
            return self.ui.render(
                self.state,
                self.page,
                fox_cursor=self.fox_cursor,
                shadow_cursor=self.shadow_cursor,
                ctrl_cursor=self.ctrl_cursor,
                toast=active_toast,
                opsec=self.opsec,
            )


def generate_screenshots(out_dir: str) -> List[Path]:
    """Generate 5 exact 320x170 PNG screenshots for visual QA & Cardputer Zero App Store."""
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    ui = GhostWatchUI()
    eng = StandaloneEngine()

    demo_wifi = [
        EmitterItem("2C:AA:8E:11:4A:9B", "WyzeCam", "WiFi", 6, -46, -42, True, 71, 18),
        EmitterItem("DC:DA:0C:78:21:0F", "Espressif", "WiFi", 11, -55, -52, True, 71, 14),
        EmitterItem("B0:BE:76:90:12:AA", "HomeNet_2G", "WiFi", 1, -48, -46, False, 0, 6),
        EmitterItem("44:D9:E7:22:8C:10", "UniFi-Lab", "WiFi", 6, -61, -59, False, 0, 4),
        EmitterItem("E8:9F:80:41:55:D1", "Neighbor_5G", "WiFi", 11, -72, -70, False, 0, 2),
        EmitterItem("A4:CF:12:89:33:E2", "Espressif", "WiFi", 3, -68, -66, False, 35, 3),
        EmitterItem("94:83:C4:10:0B:77", "GL-MT3000", "WiFi", 9, -64, -62, False, 0, 5),
    ]
    demo_ble = [
        EmitterItem("F1:A2:33:44:55:01", "AirTag", "BLE", 37, -58, -55, False, 0, 2),
        EmitterItem("D2:4B:19:88:7C:12", "Tile", "BLE", 38, -74, -71, False, 0, 1),
    ]

    # Seed realistic state via StandaloneEngine
    st = GhostWatchState()
    st.sim_mode = "teleport"
    st.zone_name = "HOME"
    st.zone_pct = 95
    st.zone_saved_cnt = 3
    for _ in range(7):
        eng.step_1hz(st, demo_wifi, demo_ble, None)
    st.zone_name = "HOME"
    st.zone_pct = 95
    st.zone_conflict = True
    st.s_rf = 92
    st.s_kin = 90
    st.s_snr = 18
    st.s_jam = 12
    st.score = 96
    st.level = 3
    st.jacc_pct = 94
    st.i154_cnt = 2
    st.summary = "ZONE 'HOME' SPOOF (2410m) + TELEPORT"

    # 1. Sentinel
    p1 = out / "1_sentinel.png"
    ui.render(st, page=0).save(p1)

    # 2. 2.4 GHz Spectrum (show lively Ghost Board 16-ch spectrum)
    st_spec = GhostWatchState(**st.__dict__)
    st_spec.board_connected = True
    st_spec.source_mode = "GHOST_BOARD"
    st_spec.sim_mode = "off"
    st_spec.zone_conflict = False
    st_spec.ed_dbm = [-88, -62, -49, -64, -84, -79, -56, -42, -58, -81, -86, -74, -52, -46, -68, -89]
    st_spec.ed_base = [-90.0, -72.0, -64.0, -75.0, -86.0, -84.0, -70.0, -61.0, -71.0, -84.0, -88.0, -80.0, -69.0, -63.0, -76.0, -90.0]
    st_spec.ed_peak_dbm = -42
    st_spec.ed_delta_db = 9.4
    st_spec.s_jam = 38
    p2 = out / "2_spectrum.png"
    ui.render(st_spec, page=1).save(p2)

    # 3. Skyplot & RF Zone
    st_sky = GhostWatchState(**st_spec.__dict__)
    st_sky.zone_name = "HOME"
    st_sky.zone_pct = 95
    st_sky.zone_saved_cnt = 3
    st_sky.zone_conflict = False
    st_sky.has_fix = True
    st_sky.lat = 30.26724
    st_sky.lon = -97.74312
    st_sky.sats = 10
    st_sky.snr_mean = 37.4
    st_sky.snr_sd = 6.2
    p3 = out / "3_skyplot.png"
    ui.render(st_sky, page=2).save(p3)

    # 4. CSI Perimeter Sentry (Armed + Breach sparkline)
    st_csi = GhostWatchState(**st_sky.__dict__)
    st_csi.csi_thresh = 45
    st_csi.csi_hist = [
        8, 9, 11, 10, 12, 9, 8, 10, 11, 13, 10, 9, 8, 11, 14, 12,
        10, 9, 12, 15, 22, 38, 62, 78, 71, 52, 31, 19, 14, 11, 10, 12,
        11, 9, 10, 13, 18, 29, 54, 84, 79, 63, 48, 34, 21, 16, 14, 12,
    ]
    st_csi.csi_mot = 78
    st_csi.csi_alert = True
    st_csi.sentry_state = 11
    st_csi.breach_cnt = 2
    st_csi.breach_log = [(142, 78), (219, 84)]
    p4 = out / "4_csi_sentry.png"
    ui.render(st_csi, page=3).save(p4)

    # 5. Foxhunt & Hidden Camera Detector
    st_fox = GhostWatchState(**st_sky.__dict__)
    st_fox.emitters = demo_wifi + demo_ble
    st_fox.cam_suspects = 2
    st_fox.top_cam_score = 71
    st_fox.fox_active = True
    st_fox.fox_mac = "2C:AA:8E:11:4A:9B"
    st_fox.fox_label = "WyzeCam"
    st_fox.fox_rssi = -46
    st_fox.fox_peak = -42
    st_fox.fox_pps = 18
    st_fox.geiger_audio = True
    p5 = out / "5_foxhunt.png"
    ui.render(st_fox, page=4, fox_cursor=0).save(p5)

    return [p1, p2, p3, p4, p5]


def run_preview() -> None:
    """Interactive desktop Tkinter preview (scaled 2x to 640x340) for testing on PC/Mac."""
    import random
    import tkinter as tk
    from PIL import ImageTk

    app = GhostWatchApp()
    app.state.sim_mode = "walk"

    # On Windows/macOS where Linux `iw`/`bluetoothctl` aren't present, feed realistic
    # demo emitters with gentle RSSI drift so Spectrum, Foxhunt, Zones & Sentry feel live.
    if os.name != "posix":
        demo_wifi = [
            EmitterItem("2C:AA:8E:11:4A:9B", "WyzeCam", "WiFi", 6, -46, -42, True, 71, 18),
            EmitterItem("DC:DA:0C:78:21:0F", "Espressif", "WiFi", 11, -55, -52, True, 71, 14),
            EmitterItem("B0:BE:76:90:12:AA", "HomeNet_2G", "WiFi", 1, -48, -46, False, 0, 6),
            EmitterItem("44:D9:E7:22:8C:10", "UniFi-Lab", "WiFi", 6, -61, -59, False, 0, 4),
            EmitterItem("E8:9F:80:41:55:D1", "Neighbor_5G", "WiFi", 11, -72, -70, False, 0, 2),
            EmitterItem("94:83:C4:10:0B:77", "GL-MT3000", "WiFi", 9, -64, -62, False, 0, 5),
        ]
        demo_ble = [
            EmitterItem("F1:A2:33:44:55:01", "AirTag", "BLE", 37, -58, -55, False, 0, 2),
            EmitterItem("D2:4B:19:88:7C:12", "Tile", "BLE", 38, -74, -71, False, 0, 1),
        ]

        def _demo_snapshot():
            for e in demo_wifi:
                e.rssi = max(-92, min(-32, e.rssi + random.choice((-2, -1, 0, 0, 1, 2))))
                e.peak_rssi = max(e.peak_rssi, e.rssi)
            for b in demo_ble:
                b.rssi = max(-92, min(-38, b.rssi + random.choice((-1, 0, 1))))
                b.peak_rssi = max(b.peak_rssi, b.rssi)
            return list(demo_wifi), list(demo_ble)

        app.rf_scan.snapshot = _demo_snapshot  # type: ignore[method-assign]

    app.start_sources()

    root = tk.Tk()
    root.title("GhostWatch — Cardputer Zero Preview (320x170 @ 2x)")
    root.configure(bg="#080d16")
    root.lift()
    root.attributes("-topmost", True)
    root.after(600, lambda: root.attributes("-topmost", False))
    root.focus_force()
    lbl = tk.Label(root, bg="#080d16")
    lbl.pack(padx=8, pady=8)

    tk_key_map = {
        "Escape": "ESC", "q": "QUIT", "1": "TAB_0", "2": "TAB_1", "3": "TAB_2",
        "4": "TAB_3", "5": "TAB_4", "6": "TAB_5", "7": "TAB_6",
        "8": "DIGIT_8", "9": "DIGIT_9", "0": "DIGIT_0", "BackSpace": "BACKSPACE",
        "Tab": "NEXT", "Left": "PREV", "Right": "NEXT", "Up": "UP", "Down": "DOWN",
        "Return": "ENTER", "space": "ENTER", "s": "SIM", "z": "ZONE",
        "m": "MUTE", "r": "RECAL", "c": "CLEAR", "x": "STOP",
        "v": "VIEW", "p": "PRIVACY", "w": "WATCH", "i": "IGNORE",
        "b": "KEY_B", "a": "KEY_A",
    }

    def on_key(ev):
        act = tk_key_map.get(ev.keysym) or tk_key_map.get(ev.char.lower())
        if act:
            app.handle_action(act)
            if not app.running:
                root.destroy()

    root.bind("<Key>", on_key)
    photo_ref = [None]
    splash_f = [0]
    splash_total = 92

    def loop():
        if not app.running:
            root.destroy()
            return
        app.tick()
        if splash_f[0] < splash_total:
            img = app.ui.render_splash(splash_f[0], splash_total).resize((W * 2, H * 2))
            splash_f[0] += 1
            delay_ms = 55
        else:
            img = app.render_frame().resize((W * 2, H * 2))
            delay_ms = 100
        photo_ref[0] = ImageTk.PhotoImage(img)
        lbl.configure(image=photo_ref[0])
        root.after(delay_ms, loop)

    try:
        loop()
        root.mainloop()
    finally:
        app.stop_sources()


def run_framebuffer() -> None:
    """Live Cardputer Zero framebuffer + evdev loop."""
    fb = FramebufferDisplay("/dev/fb0")
    if not fb.open():
        print("Error: Could not open /dev/fb0 (run on Cardputer Zero, or use --preview).", file=sys.stderr)
        sys.exit(1)

    kb = EvdevKeyboard()
    kb.open()
    app = GhostWatchApp()

    def _sig(_s, _f):
        app.running = False

    signal.signal(signal.SIGINT, _sig)
    signal.signal(signal.SIGTERM, _sig)

    app.start_sources()
    try:
        # Cyberpunk glitch boot splash (~5.0s with 2.75s GhostWatch hold; any key skips)
        splash_total = 92
        for f in range(splash_total):
            if not app.running or kb.poll_actions():
                break
            fb.push(app.ui.render_splash(f, splash_total))
            time.sleep(0.055)

        while app.running:
            for act in kb.poll_actions():
                app.handle_action(act)
                if not app.running:
                    break
            app.tick()
            fb.push(app.render_frame())
            time.sleep(0.08)
    finally:
        app.stop_sources()
        kb.close()
        fb.close()


def main() -> None:
    parser = argparse.ArgumentParser(description="GhostWatch for M5Stack Cardputer Zero")
    parser.add_argument("--preview", action="store_true", help="Launch interactive 2x desktop Tkinter preview")
    parser.add_argument("--screenshots", metavar="DIR", help="Render 5 exact 320x170 App Store PNGs into DIR")
    args = parser.parse_args()

    if args.screenshots:
        paths = generate_screenshots(args.screenshots)
        for p in paths:
            print(f"Saved {p}")
    elif args.preview:
        run_preview()
    else:
        run_framebuffer()


if __name__ == "__main__":
    main()
