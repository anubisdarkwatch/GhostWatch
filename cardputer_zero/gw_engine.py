"""GhostWatch Cardputer Zero — Core Data Model, 6-Sensor Fusion, RF Zones & Simulators.

Runs natively in Standalone mode (using Cardputer Zero's Linux Wi-Fi, Bluetooth,
optional USB/Grove NMEA GPS, and 1W speaker) OR automatically merges live telemetry
from an ESP32-C6 Ghost Board plugged into USB-C / Grove UART.
"""

from __future__ import annotations

import json
import math
import os
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple


SIM_MODES = ("off", "walk", "teleport", "snr", "jam", "drone")
LEVEL_NAMES = ("NOMINAL", "ADVISORY", "WARNING", "CRITICAL")

# Common IP / spy-camera & IoT video module OUI prefixes (XX:XX:XX)
CAM_OUIS: Dict[str, str] = {
    "24:0A:C4": "Espressif", "30:AE:A4": "Espressif", "7C:9E:BD": "Espressif",
    "A4:CF:12": "Espressif", "C8:F0:9E": "Espressif", "DC:DA:0C": "Espressif",
    "58:8C:81": "Espressif", "D8:1F:12": "TuyaCam",   "10:D5:61": "TuyaCam",
    "50:8A:06": "TuyaCam",   "70:89:76": "TuyaCam",   "28:57:BE": "Hikvision",
    "4C:BD:8F": "Hikvision", "C0:56:E3": "Hikvision", "BC:AD:28": "Hikvision",
    "3C:EF:8C": "Dahua",     "A0:BD:1D": "Dahua",     "E0:50:8B": "Dahua",
    "2C:AA:8E": "WyzeCam",   "7C:78:B2": "WyzeCam",   "D0:3F:27": "WyzeCam",
    "78:11:DC": "XiaomiCam", "EC:71:DB": "Reolink",   "B4:6D:83": "Reolink",
    "F4:B8:5E": "BlinkCam",  "00:40:8C": "AxisCam",   "AC:CC:8E": "AxisCam",
    "34:3E:A4": "RingCam",   "50:DC:E7": "RingCam",   "B0:09:DA": "RingCam",
    "9C:3D:CF": "ArloCam",   "00:62:6E": "Foscam",    "E8:AB:FA": "ShenzhCam",
}


def haversine_m(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    r = 6371000.0
    dlat = math.radians(lat2 - lat1)
    dlon = math.radians(lon2 - lon1)
    a = (
        math.sin(dlat * 0.5) ** 2
        + math.cos(math.radians(lat1))
        * math.cos(math.radians(lat2))
        * math.sin(dlon * 0.5) ** 2
    )
    return 2.0 * r * math.atan2(math.sqrt(a), math.sqrt(max(0.0, 1.0 - a)))


def lookup_cam_oui(mac: str) -> Optional[str]:
    return CAM_OUIS.get(mac.upper()[:8])


@dataclass
class SatInfo:
    constell: str = "G"  # G=GPS, R=GLO, B=BDS, E=GAL
    prn: int = 0
    el: int = 0
    az: int = 0
    snr: int = 0


@dataclass
class EmitterItem:
    mac: str
    label: str
    proto: str = "WiFi"  # WiFi / BLE / 15.4
    channel: int = 0
    rssi: int = -95
    peak_rssi: int = -95
    hidden: bool = False
    cam_score: int = 0
    pps: int = 0
    last_seen: float = 0.0


@dataclass
class DroneTrack:
    uas_id: str
    ua_type: str = "Multirotor"
    dist_m: float = -1.0
    agl_m: float = 0.0
    speed_mps: float = 0.0
    rssi: int = -80


@dataclass
class ShadowSuspect:
    kind: str
    mac: str
    score: int = 0
    cells: int = 1
    span_m: float = 0.0
    rssi: int = -85
    seen: int = 1


@dataclass
class GhostWatchState:
    # Mode: "GHOST_BOARD" (ESP32-C6 attached) or "STANDALONE" (native Pi Wi-Fi/BT/GPS)
    source_mode: str = "STANDALONE"
    board_port: str = ""
    board_connected: bool = False
    board_last_rx: float = 0.0
    gps_port: str = ""

    # Core Threat Fusion
    level: int = 0  # 0..3
    score: int = 0
    flags: int = 0
    summary: str = "Initializing GhostWatch..."
    s_rf: int = 0
    s_kin: int = 0
    s_snr: int = 0
    s_clk: int = 0
    s_con: int = 0
    s_jam: int = 0
    jacc_pct: int = 0
    disp_m: float = 0.0

    # GNSS
    has_fix: bool = False
    lat: float = 0.0
    lon: float = 0.0
    alt_m: float = 0.0
    speed_mps: float = 0.0
    sats: int = 0
    snr_mean: float = 0.0
    snr_sd: float = 0.0
    sky_sats: List[SatInfo] = field(default_factory=list)

    # RF Counts & 16-ch 2.4 GHz ED Spectrum (Ch 11..26)
    wifi_cnt: int = 0
    i154_cnt: int = 0
    ble_cnt: int = 0
    ed_dbm: List[int] = field(default_factory=lambda: [-94] * 16)
    ed_base: List[float] = field(default_factory=lambda: [-94.0] * 16)
    ed_delta_db: float = 0.0
    ed_peak_dbm: int = -94

    # CSI Perimeter Tripwire Sentry
    csi_mot: int = 0
    csi_alert: bool = False
    csi_thresh: int = 45
    csi_hist: List[int] = field(default_factory=list)
    csi_state: int = 2  # 0=CAL, 1=LOWDATA, 2=STILL, 3=MAYBE, 4=MOTION
    csi_cal_pct: int = 100
    csi_rel: int = 0
    csi_presence: bool = False
    csi_targets: int = 0
    csi_amp: int = 0
    csi_phase: int = 0
    csi_corr: int = 0
    csi_view: int = 0  # 0=GRAPH, 1=SCOPE (4-path radar)
    csi_path_sc: List[int] = field(default_factory=lambda: [0, 0, 0, 0])
    sentry_state: int = 0  # 0=disarmed, 1..5=arming, 10=armed, 11=BREACH
    breach_cnt: int = 0
    breach_log: List[Tuple[int, int]] = field(default_factory=list)  # (uptime_s, peak)

    # RF Fingerprint Zones
    zone_name: str = ""
    zone_pct: int = 0
    zone_conflict: bool = False
    zone_saved_cnt: int = 0

    # Cameras, Foxhunt, Drones, Shadow
    emitters: List[EmitterItem] = field(default_factory=list)
    cam_suspects: int = 0
    top_cam_score: int = 0
    fox_active: bool = False
    fox_mac: str = ""
    fox_label: str = ""
    fox_rssi: int = -95
    fox_peak: int = -95
    fox_pps: int = 0
    drones: List[DroneTrack] = field(default_factory=list)
    shadows: List[ShadowSuspect] = field(default_factory=list)
    drone_cnt: int = 0
    shadow_cnt: int = 0

    # Controls & OPSEC
    sim_mode: str = "off"
    ap_on: bool = True
    led_mode: str = "normal"
    geiger_audio: bool = True
    privacy_mode: bool = False
    watch_hit: bool = False
    watch_hit_label: str = ""
    uptime_s: int = 0


class RFZoneStore:
    """Persists up to 8 named RF Fingerprint Zones to JSON (~/.config/ghostwatch/zones.json)."""

    def __init__(self, path: Optional[Path] = None):
        if path is None:
            cfg_home = os.environ.get("XDG_CONFIG_HOME") or str(Path.home() / ".config")
            path = Path(cfg_home) / "ghostwatch" / "zones.json"
        self.path = path
        self.zones: List[dict] = []
        self.load()

    def load(self) -> None:
        try:
            if self.path.exists():
                data = json.loads(self.path.read_text(encoding="utf-8"))
                if isinstance(data, list):
                    self.zones = data[:8]
        except Exception:
            self.zones = []

    def _save_disk(self) -> None:
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            self.path.write_text(json.dumps(self.zones, indent=2), encoding="utf-8")
        except Exception:
            pass

    def save_zone(
        self,
        anchors: List[str],
        name: Optional[str] = None,
        has_gps: bool = False,
        lat: float = 0.0,
        lon: float = 0.0,
    ) -> Optional[str]:
        if len(anchors) < 2:
            return None
        top = anchors[:24]
        if not name:
            existing = {z.get("name", "").upper() for z in self.zones}
            for idx in range(1, 9):
                cand = f"ZONE{idx}"
                if cand not in existing:
                    name = cand
                    break
            else:
                name = "ZONE1"
        name = "".join(c for c in name if c.isalnum() or c in "_-")[:14] or "ZONE1"
        entry = {
            "name": name,
            "anchors": top,
            "has_gps": bool(has_gps),
            "lat": lat,
            "lon": lon,
        }
        for i, z in enumerate(self.zones):
            if z.get("name", "").lower() == name.lower():
                self.zones[i] = entry
                break
        else:
            if len(self.zones) >= 8:
                self.zones[-1] = entry
            else:
                self.zones.append(entry)
        self._save_disk()
        return name

    def evaluate(
        self, anchors: List[str], has_gps: bool, lat: float, lon: float
    ) -> Tuple[str, int, bool, float]:
        cur = set(anchors)
        best_name = ""
        best_pct = 0
        conflict = False
        conflict_m = 0.0

        for z in self.zones:
            z_set = set(z.get("anchors", []))
            if not z_set:
                continue
            shared = len(cur & z_set)
            pct = int((shared * 100) / len(z_set))
            if shared >= 2 and pct > best_pct:
                best_pct = pct
                best_name = z.get("name", "")
                if has_gps and z.get("has_gps") and pct >= 50:
                    dist = haversine_m(z["lat"], z["lon"], lat, lon)
                    if dist > 300.0:
                        conflict = True
                        conflict_m = dist

        if best_pct < 35:
            return ("", 0, False, 0.0)
        return (best_name, best_pct, conflict, conflict_m)


class StandaloneEngine:
    """Native Linux sensor fusion, indoor simulator, CSI-fallback tripwire & Foxhunt."""

    def __init__(self):
        self.start_ts = time.monotonic()
        self.zone_store = RFZoneStore()
        self.sim_tick = 0
        self.ref_valid = False
        self.ref_lat = 0.0
        self.ref_lon = 0.0
        self.ref_anchors: set[str] = set()
        self.prev_lat = 0.0
        self.prev_lon = 0.0
        self.prev_fix_ts = 0.0
        self.prev_ap_rssi: Optional[int] = None
        self.ap_ema_mot = 0.0
        self.sentry_armed = False
        self.sentry_arming_s = 0
        self.last_breach_s = 0
        self.ed_sweeps = 0
        self.shadow_hist: Dict[str, ShadowSuspect] = {}
        self.fox_idx = 0

    def reset_baseline(self) -> None:
        self.ref_valid = False
        self.ref_anchors.clear()
        self.prev_fix_ts = 0.0

    def toggle_sentry(self) -> None:
        self.sentry_armed = not self.sentry_armed
        self.sentry_arming_s = 5 if self.sentry_armed else 0

    def clear_breaches(self, st: GhostWatchState) -> None:
        st.breach_cnt = 0
        st.breach_log.clear()
        self.last_breach_s = 0

    def recalibrate_motion(self) -> None:
        self.prev_ap_rssi = None
        self.ap_ema_mot = 0.0

    def step_1hz(
        self,
        st: GhostWatchState,
        wifi_emitters: List[EmitterItem],
        ble_emitters: List[EmitterItem],
        live_gps: Optional[dict],
    ) -> bool:
        """Update state in Standalone mode. Returns True if a new CRITICAL/breach alert fired."""
        now = time.monotonic()
        up_s = int(now - self.start_ts)
        st.uptime_s = up_s
        alert_trigger = False

        # Merge Wi-Fi + BLE emitters and score hidden streaming cameras
        all_em: List[EmitterItem] = []
        for e in wifi_emitters:
            oui = lookup_cam_oui(e.mac)
            score = 0
            if oui:
                e.label = oui
                score += 35
            if e.hidden:
                score += 22
            if e.rssi >= -58:
                score += 14
            e.cam_score = min(100, score)
            all_em.append(e)
        for b in ble_emitters:
            all_em.append(b)
        all_em.sort(key=lambda x: (x.cam_score, x.rssi), reverse=True)
        st.emitters = all_em[:24]
        st.wifi_cnt = len(wifi_emitters)
        st.ble_cnt = len(ble_emitters)
        st.i154_cnt = 0
        st.cam_suspects = sum(1 for e in all_em if e.cam_score >= 50)
        st.top_cam_score = all_em[0].cam_score if all_em else 0

        # Track known BLE trackers in Shadow list
        for b in ble_emitters:
            if any(k in b.label for k in ("AirTag", "Tile", "SmartTag", "FMDN")):
                cur = self.shadow_hist.get(b.mac)
                if cur:
                    cur.rssi = b.rssi
                    cur.seen += 1
                    cur.score = min(100, 35 + cur.seen * 3)
                else:
                    self.shadow_hist[b.mac] = ShadowSuspect(
                        kind=b.label, mac=b.mac, score=38, cells=1, span_m=0.0, rssi=b.rssi, seen=1
                    )
        st.shadows = sorted(self.shadow_hist.values(), key=lambda s: s.score, reverse=True)[:12]
        st.shadow_cnt = sum(1 for s in st.shadows if s.score >= 50)

        # Derive 16-bin 2.4 GHz occupancy spectrum from real Wi-Fi channels (1..13 -> 16 bins)
        sim_ed_boost = 20 if (st.sim_mode == "jam" and self.sim_tick >= 5) else 0
        ed = [-94 + sim_ed_boost] * 16
        for e in wifi_emitters:
            if 1 <= e.channel <= 13:
                # Map Wi-Fi ch 1..13 (2412..2472 MHz) onto 16 802.15.4 bins (2405..2480 MHz)
                center = min(15, max(0, int(round((e.channel - 1) * 1.15 + 1))))
                for d in (-1, 0, 1):
                    idx = center + d
                    if 0 <= idx < 16:
                        val = max(-95, min(-15, e.rssi - (6 if d else 0) + sim_ed_boost))
                        if val > ed[idx]:
                            ed[idx] = val
        # Only learn the 2.4 GHz baseline once the first real Wi-Fi scan (or sim) has data,
        # preventing a false "2.4G RF JAMMING" spike when iw scan returns its first batch.
        if wifi_emitters or st.sim_mode != "off":
            self.ed_sweeps += 1
        sum_d = 0.0
        elevated = 0
        for i in range(16):
            st.ed_dbm[i] = ed[i]
            if self.ed_sweeps == 0:
                st.ed_base[i] = float(ed[i])
            elif self.ed_sweeps <= 4:
                st.ed_base[i] = float(ed[i]) if self.ed_sweeps == 1 else (st.ed_base[i] * 0.5 + ed[i] * 0.5)
            else:
                delta = ed[i] - st.ed_base[i]
                sum_d += delta
                if delta >= 14.0:
                    elevated += 1
                if delta < 10.0:
                    st.ed_base[i] = st.ed_base[i] * 0.94 + ed[i] * 0.06
        st.ed_peak_dbm = max(ed)
        st.ed_delta_db = (sum_d / 16.0) if self.ed_sweeps > 4 else 0.0

        # Standalone motion fallback (RSSI fluctuation of strongest AP)
        if wifi_emitters:
            top_rssi = max(e.rssi for e in wifi_emitters)
            if self.prev_ap_rssi is not None:
                diff = abs(top_rssi - self.prev_ap_rssi)
                inst = min(100.0, diff * 12.0)
                self.ap_ema_mot = self.ap_ema_mot * 0.65 + inst * 0.35
            self.prev_ap_rssi = top_rssi
        else:
            self.ap_ema_mot *= 0.8
        st.csi_mot = int(min(100, max(0, self.ap_ema_mot)))
        st.csi_alert = st.csi_mot >= st.csi_thresh
        st.csi_hist.append(st.csi_mot)
        if len(st.csi_hist) > 64:
            st.csi_hist = st.csi_hist[-64:]

        # Sentry state machine
        if self.sentry_armed:
            if self.sentry_arming_s > 0:
                self.sentry_arming_s -= 1
                st.sentry_state = self.sentry_arming_s or 10
            elif st.csi_mot >= st.csi_thresh:
                st.sentry_state = 11
                if self.last_breach_s == 0 or up_s >= self.last_breach_s + 4:
                    st.breach_cnt += 1
                    self.last_breach_s = up_s
                    st.breach_log.append((up_s, st.csi_mot))
                    st.breach_log = st.breach_log[-12:]
                    alert_trigger = True
            else:
                st.sentry_state = 11 if (self.last_breach_s and up_s <= self.last_breach_s + 6) else 10
        else:
            st.sentry_state = 0

        # Foxhunt RSSI tracking
        if st.fox_active and st.fox_mac:
            hit = next((e for e in all_em if e.mac.upper() == st.fox_mac.upper()), None)
            if hit:
                st.fox_rssi = hit.rssi
                if hit.rssi > st.fox_peak:
                    st.fox_peak = hit.rssi
                st.fox_pps = max(1, hit.pps)
            else:
                st.fox_pps = 0

        # GNSS source: Simulator OR live USB/Grove NMEA GPS
        st.drones = []
        if st.sim_mode != "off":
            self.sim_tick += 1
            self._apply_sim(st)
        else:
            self.sim_tick = 0
            if live_gps and live_gps.get("has_fix"):
                st.has_fix = True
                st.lat = live_gps["lat"]
                st.lon = live_gps["lon"]
                st.alt_m = live_gps.get("alt_m", 0.0)
                st.speed_mps = live_gps.get("speed_mps", 0.0)
                st.sats = live_gps.get("sats", 0)
                st.snr_mean = live_gps.get("snr_mean", 0.0)
                st.snr_sd = live_gps.get("snr_sd", 0.0)
                st.sky_sats = live_gps.get("sky_sats", [])
            else:
                st.has_fix = False
                st.sats = live_gps.get("sats", 0) if live_gps else 0
                st.snr_mean = live_gps.get("snr_mean", 0.0) if live_gps else 0.0
                st.sky_sats = live_gps.get("sky_sats", []) if live_gps else []
        st.drone_cnt = len(st.drones)

        # Evaluate saved RF Fingerprint Zones
        anchor_ids = [e.mac for e in all_em if e.rssi >= -90]
        zname, zpct, zconf, zdist = self.zone_store.evaluate(anchor_ids, st.has_fix, st.lat, st.lon)
        st.zone_name = zname
        st.zone_pct = zpct
        st.zone_conflict = zconf
        st.zone_saved_cnt = len(self.zone_store.zones)

        # 6-Sensor Fusion Scoring
        prev_lvl = st.level
        self._fuse(st, set(anchor_ids), elevated, zconf, zdist, now)
        if st.level >= 3 and prev_lvl < 3:
            alert_trigger = True
        return alert_trigger

    def _apply_sim(self, st: GhostWatchState) -> None:
        t = self.sim_tick
        base_lat, base_lon = 30.26720, -97.74310
        st.has_fix = True
        st.alt_m = 165.0

        if st.sim_mode == "walk":
            st.lat = base_lat + t * 0.000012
            st.lon = base_lon + t * 0.000008
            st.speed_mps = 1.4
            st.sky_sats = self._make_sats(uniform=False, jammed=False)
        elif st.sim_mode == "teleport":
            if t < 5:
                st.lat, st.lon, st.speed_mps = base_lat, base_lon, 1.2
            else:
                st.lat, st.lon, st.speed_mps = base_lat + 0.018, base_lon - 0.022, 420.0
            st.sky_sats = self._make_sats(uniform=False, jammed=False)
        elif st.sim_mode == "snr":
            st.lat, st.lon, st.speed_mps = base_lat + t * 0.00001, base_lon, 1.5
            st.sky_sats = self._make_sats(uniform=(t >= 5), jammed=False)
        elif st.sim_mode == "jam":
            st.lat, st.lon, st.speed_mps = base_lat, base_lon, 0.5
            st.sky_sats = self._make_sats(uniform=False, jammed=(t >= 5))
        elif st.sim_mode == "drone":
            st.lat, st.lon, st.speed_mps = base_lat, base_lon, 0.0
            st.sky_sats = self._make_sats(uniform=False, jammed=False)
            ang = (t * 14) % 360
            st.drones = [
                DroneTrack(
                    uas_id="1581F5FJD239A001SIM",
                    ua_type="Multirotor",
                    dist_m=180.0 + 40.0 * math.sin(math.radians(ang)),
                    agl_m=72.0,
                    speed_mps=14.2,
                    rssi=-62,
                )
            ]

        snrs = [s.snr for s in st.sky_sats if s.snr > 0]
        st.sats = len(snrs)
        if snrs:
            mean = sum(snrs) / len(snrs)
            var = sum((x - mean) ** 2 for x in snrs) / len(snrs)
            st.snr_mean = mean
            st.snr_sd = math.sqrt(var)
        else:
            st.snr_mean = 0.0
            st.snr_sd = 0.0

    @staticmethod
    def _make_sats(uniform: bool, jammed: bool) -> List[SatInfo]:
        specs = [
            ("G", 3, 72, 20), ("G", 8, 61, 145), ("G", 14, 48, 260),
            ("G", 21, 22, 65), ("G", 27, 16, 310), ("G", 32, 35, 195),
            ("R", 65, 58, 95), ("R", 72, 18, 230), ("E", 11, 52, 318), ("B", 19, 28, 125),
        ]
        out: List[SatInfo] = []
        for idx, (c, prn, el, az) in enumerate(specs):
            if jammed:
                if idx >= 4:
                    continue
                snr = 12 + (idx % 3)
            elif uniform:
                if c != "G":
                    continue
                snr = 43 + (idx % 2)
            else:
                snr = int(22 + (el / 90.0) * 24)
            out.append(SatInfo(constell=c, prn=prn, el=el, az=az, snr=snr))
        return out

    def _fuse(
        self,
        st: GhostWatchState,
        cur_anchors: set[str],
        elevated_ch: int,
        zconf: bool,
        zdist: float,
        now: float,
    ) -> None:
        st.s_rf = st.s_kin = st.s_snr = st.s_clk = st.s_con = st.s_jam = 0
        reasons: List[str] = []

        # 1. RF-Anchor Corroboration
        if st.has_fix and len(cur_anchors) >= 2:
            if not self.ref_valid:
                self.ref_valid = True
                self.ref_lat, self.ref_lon = st.lat, st.lon
                self.ref_anchors = set(cur_anchors)
            shared = len(self.ref_anchors & cur_anchors)
            union = len(self.ref_anchors | cur_anchors) or 1
            jacc = shared / union
            disp = haversine_m(self.ref_lat, self.ref_lon, st.lat, st.lon)
            st.jacc_pct = int(jacc * 100)
            st.disp_m = disp
            if disp >= 180.0 and jacc >= 0.55 and shared >= 2:
                st.s_rf = min(100, int(65 + (jacc - 0.5) * 70))
                reasons.append("RF-ANCHOR SPOOF")
            elif disp >= 180.0 and jacc < 0.35:
                self.ref_lat, self.ref_lon = st.lat, st.lon
                self.ref_anchors = set(cur_anchors)
        else:
            st.jacc_pct = 0
            st.disp_m = 0.0

        # Saved Zone Cold-Boot GPS Conflict
        if zconf:
            st.s_rf = max(st.s_rf, 90)
            reasons.append(f"ZONE '{st.zone_name}' SPOOF ({int(zdist)}m)")

        # 2. Kinematics
        if st.has_fix:
            if self.prev_fix_ts > 0 and (now - self.prev_fix_ts) >= 0.5:
                step_m = haversine_m(self.prev_lat, self.prev_lon, st.lat, st.lon)
                v = step_m / (now - self.prev_fix_ts)
                if v > 65.0 or st.speed_mps > 65.0:
                    st.s_kin = 90
                    reasons.append("TELEPORT JUMP")
            self.prev_lat, self.prev_lon, self.prev_fix_ts = st.lat, st.lon, now

        # 3. Uniform-SNR SDR Spoofer
        if st.sats >= 5 and st.snr_mean >= 34.0 and st.snr_sd < 2.2:
            st.s_snr = 85
            reasons.append("UNIFORM-SNR SDR SPOOF")

        # 4. Constellation / SNR Collapse
        if st.has_fix and st.sats <= 4 and st.snr_mean < 18.0:
            st.s_con = 75
            reasons.append("L1 SNR COLLAPSE")

        # 5. 2.4 GHz Jamming
        if st.ed_delta_db >= 14.0 or elevated_ch >= 6:
            st.s_jam = min(100, int(60 + st.ed_delta_db * 2.0))
            reasons.append("2.4G RF JAMMING")

        scores = [st.s_rf, st.s_kin, st.s_snr, st.s_clk, st.s_con, st.s_jam]
        top = max(scores)
        active = sum(1 for x in scores if x >= 45)
        fused = min(100, top + (15 if active >= 2 else 0))
        st.score = fused

        if fused >= 75:
            st.level = 3
        elif fused >= 50:
            st.level = 2
        elif fused >= 25:
            st.level = 1
        else:
            st.level = 0

        if reasons:
            st.summary = " + ".join(reasons[:2])
        elif st.has_fix:
            st.summary = f"Nominal: GNSS verified ({st.wifi_cnt + st.ble_cnt} RF)"
        elif st.zone_name:
            st.summary = f"Indoor RF Zone: {st.zone_name} ({st.zone_pct}%)"
        else:
            st.summary = f"Standalone RF scan ({st.wifi_cnt}W/{st.ble_cnt}B, no GPS)"
