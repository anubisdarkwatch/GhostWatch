"""GhostWatch Cardputer Zero — Hybrid Hardware Sources & Speaker Geiger Audio.

Background threads handle:
  1. Auto-detecting an ESP32-C6 Ghost Board over USB-C / Grove UART and streaming
     live $SS/$ED/$EB/$SK/$EX/$FX telemetry + sending CMD:* commands.
  2. Standalone Linux Wi-Fi (`iw dev wlan0 scan`) + Bluetooth (`bluetoothctl` / `hcitool`)
     + optional USB/Grove NMEA GNSS parsing when no Ghost Board is attached.
  3. Non-blocking 1W speaker Geiger counter clicks via ALSA (`aplay`) with a tiny
     synthesized WAV click buffer (zero extra audio library dependencies!).
"""

from __future__ import annotations

import glob
import math
import os
import re
import struct
import subprocess
import tempfile
import threading
import time
import wave
from typing import Callable, List, Optional

try:
    import serial  # type: ignore
except ImportError:
    serial = None

from gw_engine import DroneTrack, EmitterItem, GhostWatchState, SatInfo


class SpeakerGeiger:
    """Plays short pitched clicks on the Cardputer Zero's 1W ALSA speaker."""

    def __init__(self):
        self._click_files: List[str] = []
        self._lock = threading.Lock()
        self._last_click = 0.0
        self._ready = False
        self._init_wavs()

    def _init_wavs(self) -> None:
        if os.name != "posix":
            return
        try:
            tmp_dir = tempfile.mkdtemp(prefix="gw_geiger_")
            # Pre-generate 4 tiny 8 ms click WAVs (low -> high pitch as RSSI gets stronger)
            for idx, freq in enumerate((1600.0, 2200.0, 2900.0, 3600.0)):
                path = os.path.join(tmp_dir, f"c{idx}.wav")
                sr = 16000
                n = int(sr * 0.008)
                samples = bytearray()
                for i in range(n):
                    env = 1.0 - (i / n)
                    val = int(18000 * env * math.sin(2.0 * math.pi * freq * i / sr))
                    samples.extend(struct.pack("<h", val))
                with wave.open(path, "wb") as wf:
                    wf.setnchannels(1)
                    wf.setsampwidth(2)
                    wf.setframerate(sr)
                    wf.writeframes(bytes(samples))
                self._click_files.append(path)
            self._ready = True
        except Exception:
            self._ready = False

    def maybe_click(self, enabled: bool, active: bool, rssi: int) -> None:
        if not (self._ready and enabled and active):
            return
        clamped = max(-95, min(-35, rssi))
        period = 0.90 - ((clamped + 95) / 60.0) * 0.80  # 900 ms -> 100 ms
        now = time.monotonic()
        if (now - self._last_click) < period:
            return
        self._last_click = now
        tier = min(3, max(0, int((clamped + 95) / 16)))
        wav = self._click_files[tier]
        try:
            subprocess.Popen(
                ["aplay", "-q", wav],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        except OSError:
            pass


class GhostBoardLink:
    """Auto-connects to an ESP32-C6 Ghost Board on USB-C / Grove UART."""

    def __init__(self, state: GhostWatchState, lock: threading.Lock):
        self.state = state
        self.lock = lock
        self._ser = None
        self._running = False
        self._thread: Optional[threading.Thread] = None
        self._cmd_q: List[str] = []

    def start(self) -> None:
        if serial is None or self._running:
            return
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._running = False
        if self._ser:
            try:
                self._ser.write(b"CMD:BRIDGE:OFF\n")
                self._ser.flush()
            except Exception:
                pass
            try:
                self._ser.close()
            except Exception:
                pass
            self._ser = None

    def send_cmd(self, cmd: str) -> None:
        with self.lock:
            self._cmd_q.append(cmd if cmd.endswith("\n") else cmd + "\n")

    def _find_ports(self) -> List[str]:
        ports: List[str] = []
        env_p = os.environ.get("GHOSTWATCH_PORT", "").strip()
        if env_p:
            ports.append(env_p)
        for pat in ("/dev/ttyACM*", "/dev/ttyUSB*", "/dev/ttyAMA*", "/dev/serial0"):
            ports.extend(sorted(glob.glob(pat)))
        return ports

    def _loop(self) -> None:
        while self._running:
            if self._ser is None:
                for p in self._find_ports():
                    if not self._running:
                        return
                    try:
                        ser = serial.Serial(
                            p, 115200, timeout=0.25, rtscts=False, dsrdtr=False
                        )
                        # Enable USB-C companion telemetry bridge (harmless on UART0)
                        try:
                            ser.write(b"\nCMD:BRIDGE:ON\n")
                            ser.flush()
                        except Exception:
                            pass
                        # Sniff briefly for GhostWatch $SS/$ED/$EX frames
                        t0 = time.monotonic()
                        re_pinged = False
                        matched = False
                        while time.monotonic() - t0 < 2.2 and self._running:
                            if not re_pinged and (time.monotonic() - t0) >= 0.8:
                                re_pinged = True
                                try:
                                    ser.write(b"CMD:BRIDGE:ON\n")
                                    ser.flush()
                                except Exception:
                                    pass
                            raw = ser.readline().decode("utf-8", "ignore").strip()
                            if any(tag in raw for tag in ("$SS,", "$ED,", "$EX,", "$FX,")):
                                matched = True
                                self._parse_line(raw)
                                break
                        if matched:
                            self._ser = ser
                            # Automatically sync ESP32-C6 UTC clock from Cardputer Zero Linux clock
                            try:
                                ep = int(time.time())
                                if ep > 1700000000:
                                    ser.write(f"CMD:TIME:{ep}\n".encode("utf-8"))
                                    ser.flush()
                            except Exception:
                                pass
                            with self.lock:
                                self.state.board_connected = True
                                self.state.board_port = p
                                self.state.source_mode = "GHOST_BOARD"
                                self.state.board_last_rx = time.monotonic()
                            break
                        ser.close()
                    except Exception:
                        continue
                if self._ser is None:
                    time.sleep(2.5)
                continue

            # Connected read/write loop
            try:
                with self.lock:
                    cmds = list(self._cmd_q)
                    self._cmd_q.clear()
                for c in cmds:
                    self._ser.write(c.encode("utf-8"))

                raw = self._ser.readline().decode("utf-8", "ignore").strip()
                if raw:
                    self._parse_line(raw)
                elif time.monotonic() - self.state.board_last_rx > 6.0:
                    raise IOError("Ghost Board link timeout")
            except Exception:
                try:
                    self._ser.close()
                except Exception:
                    pass
                self._ser = None
                with self.lock:
                    self.state.board_connected = False
                    self.state.source_mode = "STANDALONE"
                time.sleep(1.5)

    def _parse_line(self, line: str) -> None:
        now = time.monotonic()
        with self.lock:
            s = self.state
            if "$SS," in line:
                f = line.split("$SS,", 1)[1].split(",")
                if len(f) >= 18:
                    s.board_connected = True
                    s.source_mode = "GHOST_BOARD"
                    s.board_last_rx = now
                    s.level = int(f[0])
                    s.score = int(f[1])
                    s.flags = int(f[2], 16)
                    # Derive per-detector bars from Ghost Board alert_flags bitmask
                    s.s_rf  = max(s.score, 75) if (s.flags & 0x01) else 0
                    s.s_kin = max(s.score, 75) if (s.flags & 0x02) else 0
                    s.s_snr = max(s.score, 75) if (s.flags & 0x04) else 0
                    s.s_clk = max(s.score, 75) if (s.flags & 0x08) else 0
                    s.s_con = max(s.score, 75) if (s.flags & 0x10) else 0
                    s.s_jam = max(s.score, 75) if (s.flags & 0x20) else 0
                    s.sats = int(f[3])
                    s.snr_mean = int(f[4]) / 10.0
                    s.wifi_cnt = int(f[5])
                    s.i154_cnt = int(f[6])
                    s.ble_cnt = int(f[7])
                    s.drone_cnt = int(f[8])
                    s.shadow_cnt = int(f[9])
                    s.csi_mot = int(f[10])
                    s.csi_alert = bool(int(f[11]))
                    s.jacc_pct = int(f[12])
                    s.disp_m = float(int(f[13]))
                    s.ed_delta_db = int(f[14]) / 10.0
                    s.sim_mode = f[15]
                    s.ap_on = bool(int(f[16]))
                    s.led_mode = f[17]
                    if len(f) >= 20 and f[18] != "-":
                        s.drones = [DroneTrack(uas_id=f[18], dist_m=float(int(f[19])))]
                    elif s.drone_cnt == 0:
                        s.drones = []
                    if len(f) >= 21:
                        s.summary = ",".join(f[20:])
                    s.csi_hist.append(s.csi_mot)
                    if len(s.csi_hist) > 64:
                        s.csi_hist = s.csi_hist[-64:]
            elif "$ED," in line:
                f = line.split("$ED,", 1)[1].split(",")
                if len(f) >= 16:
                    s.ed_dbm = [int(x) for x in f[:16]]
                    s.ed_peak_dbm = max(s.ed_dbm)
                    s.board_last_rx = now
            elif "$EB," in line:
                f = line.split("$EB,", 1)[1].split(",")
                if len(f) >= 16:
                    s.ed_base = [float(int(x)) for x in f[:16]]
            elif "$SK," in line:
                f = line.split("$SK,", 1)[1].split(",")
                sats: List[SatInfo] = []
                for tok in f[1:]:
                    parts = tok.split(":")
                    if len(parts) == 5:
                        try:
                            sats.append(
                                SatInfo(
                                    constell=parts[0],
                                    prn=int(parts[1]),
                                    el=int(parts[2]),
                                    az=int(parts[3]) % 360,
                                    snr=int(parts[4]),
                                )
                            )
                        except ValueError:
                            pass
                s.sky_sats = sats
            elif "$EX," in line:
                f = line.split("$EX,", 1)[1].split(",")
                if len(f) >= 13:
                    s.zone_name = "" if f[0] == "-" else f[0]
                    s.zone_pct = int(f[1])
                    s.zone_conflict = bool(int(f[2]))
                    s.sentry_state = int(f[3])
                    s.breach_cnt = int(f[4])
                    s.cam_suspects = int(f[5])
                    s.top_cam_score = int(f[6])
                    s.fox_active = bool(int(f[7]))
                    s.fox_rssi = int(f[8])
                    s.fox_peak = int(f[9])
                    s.fox_pps = int(f[10])
                    s.fox_label = "" if f[11] == "-" else f[11]
                    s.fox_mac = "" if f[12] == "-" else f[12]
                    if len(f) >= 14:
                        s.zone_saved_cnt = int(f[13])
                    if len(f) >= 22:
                        s.csi_state = int(f[14])
                        s.csi_cal_pct = int(f[15])
                        s.csi_rel = int(f[16])
                        s.csi_presence = bool(int(f[17]))
                        s.csi_targets = int(f[18])
                        s.csi_amp = int(f[19])
                        s.csi_phase = int(f[20])
                        s.csi_corr = int(f[21])
                    if len(f) >= 23 and ":" in f[22]:
                        parts = f[22].split(":")
                        if len(parts) == 4:
                            try:
                                s.csi_path_sc = [int(x) for x in parts]
                            except ValueError:
                                pass
                    s.board_last_rx = now
            elif "$FX," in line:
                f = line.split("$FX,", 1)[1].split(",")
                if len(f) >= 7:
                    s.fox_active = bool(int(f[0]))
                    s.fox_rssi = int(f[1])
                    s.fox_peak = int(f[2])
                    s.fox_pps = int(f[3])
                    s.fox_label = f[5]
                    s.fox_mac = f[6]
                    s.board_last_rx = now


class LinuxRfScanner:
    """Background Wi-Fi (`iw`) + BLE (`bluetoothctl`) scanner for Standalone Cardputer Zero mode."""

    def __init__(self):
        self.lock = threading.Lock()
        self.wifi: List[EmitterItem] = []
        self.ble: List[EmitterItem] = []
        self._running = False
        self._thread: Optional[threading.Thread] = None

    def start(self) -> None:
        if os.name != "posix" or self._running:
            return
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._running = False

    def snapshot(self):
        with self.lock:
            return list(self.wifi), list(self.ble)

    def _loop(self) -> None:
        while self._running:
            w = self._scan_wifi()
            b = self._scan_ble()
            with self.lock:
                if w:
                    self.wifi = w
                if b:
                    self.ble = b
            time.sleep(3.0)

    def _scan_wifi(self) -> List[EmitterItem]:
        for cmd in (["sudo", "-n", "iw", "dev", "wlan0", "scan"], ["iw", "dev", "wlan0", "scan"]):
            try:
                out = subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL, timeout=10)
                return self._parse_iw(out)
            except Exception:
                continue
        return []

    @staticmethod
    def _parse_iw(out: str) -> List[EmitterItem]:
        now = time.monotonic()
        items: List[EmitterItem] = []
        mac, ssid, rssi, ch = "", "", -95, 0
        hidden = False

        def flush() -> None:
            if mac:
                items.append(
                    EmitterItem(
                        mac=mac,
                        label=(ssid or "<hidden>")[:16],
                        proto="WiFi",
                        channel=ch,
                        rssi=rssi,
                        peak_rssi=rssi,
                        hidden=hidden or (ssid == ""),
                        last_seen=now,
                    )
                )

        for line in out.splitlines():
            m = re.match(r"^BSS\s+([0-9a-fA-F:]{17})", line)
            if m:
                flush()
                mac, ssid, rssi, ch, hidden = m.group(1).upper(), "", -95, 0, False
                continue
            m = re.match(r"\s*signal:\s*(-?\d+)", line)
            if m:
                rssi = int(m.group(1))
                continue
            m = re.match(r"\s*DS Parameter set: channel\s+(\d+)", line)
            if m:
                ch = int(m.group(1))
                continue
            m = re.match(r"\s*freq:\s*(\d+)", line)
            if m and ch == 0:
                freq = int(m.group(1))
                if 2412 <= freq <= 2472:
                    ch = (freq - 2407) // 5
                continue
            m = re.match(r"\s*SSID:\s*(.*)", line)
            if m:
                val = m.group(1).strip()
                if not val or val.startswith("\\x00"):
                    hidden = True
                else:
                    ssid = val
        flush()
        items.sort(key=lambda x: x.rssi, reverse=True)
        return items[:48]

    def _scan_ble(self) -> List[EmitterItem]:
        """Lightweight passive read of BlueZ discovered devices (with periodic 2s sweep)."""
        try:
            self._ble_tick = getattr(self, "_ble_tick", 0) + 1
            if self._ble_tick % 4 == 1:
                subprocess.run(
                    ["bluetoothctl", "--timeout", "2", "scan", "on"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=4,
                )
            out = subprocess.check_output(
                ["bluetoothctl", "devices"],
                text=True,
                stderr=subprocess.DEVNULL,
                timeout=3,
            )
        except Exception:
            return []
        now = time.monotonic()
        items: List[EmitterItem] = []
        for line in out.splitlines():
            m = re.match(r"^Device\s+([0-9A-F:]{17})\s*(.*)", line.strip())
            if not m:
                continue
            mac = m.group(1).upper()
            name = m.group(2).strip() or "BLE"
            tag = name[:14]
            low = name.lower()
            if "airtag" in low or "findmy" in low:
                tag = "AirTag"
            elif "tile" in low:
                tag = "Tile"
            elif "smarttag" in low:
                tag = "SmartTag"
            items.append(
                EmitterItem(
                    mac=mac, label=tag, proto="BLE", channel=37, rssi=-78, peak_rssi=-78, last_seen=now
                )
            )
        return items[:24]


class LinuxGpsReader:
    """Optional standalone NMEA GNSS reader for USB or Grove UART GPS receivers (9600 bps)."""

    def __init__(self, skip_port_fn: Optional[Callable[[], str]] = None):
        self._skip_port_fn = skip_port_fn
        self._lock = threading.Lock()
        self._running = False
        self._thread: Optional[threading.Thread] = None
        self._port = ""
        self._data: dict = {
            "has_fix": False,
            "lat": 0.0,
            "lon": 0.0,
            "alt_m": 0.0,
            "speed_mps": 0.0,
            "sats": 0,
            "snr_mean": 0.0,
            "snr_sd": 0.0,
            "sky_sats": [],
            "port": "",
        }
        self._sat_map: dict = {}

    def start(self) -> None:
        if os.name != "posix" or serial is None or self._running:
            return
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._running = False

    def snapshot(self) -> Optional[dict]:
        with self._lock:
            if not self._port:
                return None
            out = dict(self._data)
            out["sky_sats"] = list(self._data["sky_sats"])
            return out

    @staticmethod
    def _nmea_deg(val: str, hemi: str) -> Optional[float]:
        if not val or "." not in val:
            return None
        try:
            dot = val.index(".")
            deg = float(val[: dot - 2])
            mins = float(val[dot - 2 :])
            out = deg + mins / 60.0
            if hemi in ("S", "W"):
                out = -out
            return out
        except ValueError:
            return None

    def _find_ports(self) -> List[str]:
        skip = self._skip_port_fn() if self._skip_port_fn else ""
        ports: List[str] = []
        env_p = os.environ.get("GHOSTWATCH_GPS_PORT", "").strip()
        if env_p and env_p != skip:
            ports.append(env_p)
        for pat in ("/dev/ttyACM*", "/dev/ttyUSB*", "/dev/ttyAMA*", "/dev/serial0"):
            for p in sorted(glob.glob(pat)):
                if p != skip and p not in ports:
                    ports.append(p)
        return ports

    def _loop(self) -> None:
        ser = None
        last_rx = 0.0
        while self._running:
            if ser is None:
                for p in self._find_ports():
                    if not self._running:
                        return
                    try:
                        cand = serial.Serial(p, 9600, timeout=0.35)
                        t0 = time.monotonic()
                        matched = False
                        while time.monotonic() - t0 < 1.8 and self._running:
                            raw = cand.readline().decode("ascii", "ignore").strip()
                            if raw.startswith("$") and any(
                                raw[1:6].endswith(k) for k in ("GGA", "RMC", "GSV", "GSA")
                            ):
                                matched = True
                                self._parse_nmea(raw)
                                break
                        if matched:
                            ser = cand
                            last_rx = time.monotonic()
                            with self._lock:
                                self._port = p
                                self._data["port"] = p
                            break
                        cand.close()
                    except Exception:
                        continue
                if ser is None:
                    time.sleep(4.0)
                continue

            # If GhostBoard claimed this port, yield it cleanly
            if self._skip_port_fn and self._skip_port_fn() == self._port:
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                with self._lock:
                    self._port = ""
                    self._data["port"] = ""
                    self._data["has_fix"] = False
                continue

            try:
                raw = ser.readline().decode("ascii", "ignore").strip()
                if raw.startswith("$"):
                    last_rx = time.monotonic()
                    self._parse_nmea(raw)
                elif time.monotonic() - last_rx > 6.0:
                    raise IOError("GPS timeout")
            except Exception:
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                with self._lock:
                    self._port = ""
                    self._data["port"] = ""
                    self._data["has_fix"] = False
                time.sleep(2.5)

    def _parse_nmea(self, line: str) -> None:
        if "*" in line:
            line = line.split("*", 1)[0]
        f = line.split(",")
        if len(f) < 6:
            return
        hdr = f[0][1:]
        kind = hdr[-3:]
        with self._lock:
            if kind == "GGA" and len(f) >= 10:
                fix_q = int(f[6]) if f[6].isdigit() else 0
                lat = self._nmea_deg(f[2], f[3])
                lon = self._nmea_deg(f[4], f[5])
                self._data["has_fix"] = fix_q > 0 and lat is not None and lon is not None
                if lat is not None and lon is not None:
                    self._data["lat"] = lat
                    self._data["lon"] = lon
                try:
                    if f[9]:
                        self._data["alt_m"] = float(f[9])
                except ValueError:
                    pass
            elif kind == "RMC" and len(f) >= 8:
                if f[2] == "A":
                    lat = self._nmea_deg(f[3], f[4])
                    lon = self._nmea_deg(f[5], f[6])
                    if lat is not None and lon is not None:
                        self._data["has_fix"] = True
                        self._data["lat"] = lat
                        self._data["lon"] = lon
                    try:
                        if f[7]:
                            self._data["speed_mps"] = float(f[7]) * 0.514444
                    except ValueError:
                        pass
            elif kind == "GSV" and len(f) >= 8:
                talker = hdr[:2]
                c_map = {"GP": "G", "GL": "R", "GA": "E", "GB": "B", "BD": "B"}
                constell = c_map.get(talker, "G")
                if f[2] == "1":
                    self._sat_map = {k: v for k, v in self._sat_map.items() if k[0] != constell}
                idx = 4
                while idx + 3 < len(f):
                    try:
                        prn = int(f[idx])
                        el = int(f[idx + 1]) if f[idx + 1] else 0
                        az = int(f[idx + 2]) % 360 if f[idx + 2] else 0
                        snr = int(f[idx + 3]) if f[idx + 3] else 0
                        self._sat_map[(constell, prn)] = SatInfo(
                            constell=constell, prn=prn, el=el, az=az, snr=snr
                        )
                    except ValueError:
                        pass
                    idx += 4
                sats = list(self._sat_map.values())
                self._data["sky_sats"] = sats[:24]
                snrs = [s.snr for s in sats if s.snr > 0]
                self._data["sats"] = len(snrs)
                if snrs:
                    mean = sum(snrs) / len(snrs)
                    var = sum((x - mean) ** 2 for x in snrs) / len(snrs)
                    self._data["snr_mean"] = mean
                    self._data["snr_sd"] = math.sqrt(var)
                else:
                    self._data["snr_mean"] = 0.0
                    self._data["snr_sd"] = 0.0
