"""GhostWatch Cardputer Zero — Hidden Konami-Code TSCM Vault & Orbic Rayhunter Bridge.

100% defensive / passive counter-surveillance toolkit:
  1. TSCM Watchlist (ALPR/Flock, Bodycam/Axon, Covert Cameras, Pineapple OUI)
  2. Room Bug Sweep Baseline Delta (NEW / HOT emitters)
  3. Evil-Twin AP Clone Detector (duplicate SSID with mismatched vendor OUI)
  4. Orbic / EFF Rayhunter Live Cellular IMSI-Catcher Monitor (HTTP API poll)
  5. OPSEC Blackout Stealth Watch
"""

from __future__ import annotations

import json
import os
import threading
import time
import urllib.request
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Set, Tuple

from gw_engine import EmitterItem, GhostWatchState


@dataclass
class VaultHit:
    tag: str
    label: str
    mac: str
    channel: int
    rssi: int
    conf: int = 2  # 1=LOW, 2=MED, 3=HIGH per-signature confidence


@dataclass
class RayhunterStatus:
    connected: bool = False
    url: str = "http://192.168.1.1:8080"
    recording: bool = False
    warnings: int = 0
    severity: str = "OFFLINE"  # OFFLINE / CLEAN / LOW / MEDIUM / HIGH
    detail: str = "Plug Rayhunter Orbic into USB-A"
    last_poll: float = 0.0


@dataclass
class VaultState:
    active: bool = False
    blackout: bool = False
    tscm_hits: List[VaultHit] = field(default_factory=list)
    room_locked: bool = False
    room_base_cnt: int = 0
    sweep_hits: List[VaultHit] = field(default_factory=list)
    evil_twins: List[Tuple[str, str, str]] = field(default_factory=list)  # (ssid, oui1, oui2)
    rayhunter: RayhunterStatus = field(default_factory=RayhunterStatus)


HIGH_CAM_OUI_SET = {
    "2C:AA:8E", "7C:78:B2", "D0:3F:27", "28:57:BE", "4C:BD:8F", "BC:AD:28",
    "3C:EF:8C", "A0:BD:1D", "E0:50:8B", "EC:71:DB", "B4:6D:83", "F4:B8:5E",
    "00:40:8C", "AC:CC:8E", "00:62:6E", "34:3E:A4", "50:DC:E7", "9C:3D:CF",
}
LOW_CAM_OUI_SET = {
    "D8:1F:12", "10:D5:61", "50:8A:06",
    "24:0A:C4", "DC:DA:0C", "58:8C:81", "A4:CF:12", "30:AE:A4", "7C:9E:BD",
}
SONOS_OUI_SET = {"00:0E:58", "5C:AA:FD", "94:9F:3E", "B8:E9:37"}


def classify_tscm(em: EmitterItem) -> Tuple[Optional[str], int]:
    """Returns (tag, confidence 1..3) using IEEE OUIs & covert device signatures."""
    mac_u = em.mac.upper()
    oui = mac_u[:8]
    if oui == "00:13:37":
        return "HACK", 3
    if oui in SONOS_OUI_SET:
        return "MIC", 2

    low = em.label.lower()
    if any(k in low for k in ("flock", "alpr", "penguin", "pigvision", "genetec", "redflex")):
        return "ALPR", 3
    if any(k in low for k in ("axon", "ab2-", "ab3-", "ab4-", "bodycam", "bodyworn", "taser", "vievu", "watchguard", "zepcam")):
        return "BODYCAM", 3
    if any(k in low for k in ("ray-ban", "spectacles")):
        return "META", 3
    if any(k in low for k in ("plaud", "voicerec")):
        return "REC", 3
    if any(low.startswith(k) for k in ("hc-05", "hc-06", "hc-03", "rn42", "bt04-a")):
        return "SKIM", 3
    if any(k in low for k in ("pineapple", "karma", "pwned", "pwnagotchi", "flipper", "ghostesp", "wardrive")):
        return "HACK", 3
    if any(k in low for k in ("googlehome", "sonos")):
        return "MIC", 2
    if any(k in low for k in ("airtag", "tile", "smarttag", "fmdn")):
        return "TRACKER", 3
    if any(k in low for k in ("wyze", "hikvision", "dahua", "reolink", "blink", "verkada", "insta360", "ipc_", "cam_")):
        return "CAM", 3
    if oui in HIGH_CAM_OUI_SET:
        return ("HIDCAM" if em.hidden else "CAM"), 3
    if oui in LOW_CAM_OUI_SET:
        return ("HIDCAM" if em.hidden else "CAM"), 1
    if em.hidden and em.rssi >= -54:
        return "HIDHOT", 2
    return None, 0


class OrbicRayhunterPoller:
    """Non-blocking HTTP poller for EFF Rayhunter running on a USB-tethered Orbic RC400L."""

    def __init__(self, vault_state: VaultState, lock: threading.RLock):
        self.vs = vault_state
        self.lock = lock
        self._running = False
        self._thread: Optional[threading.Thread] = None
        base = os.environ.get("GHOSTWATCH_RAYHUNTER_URL", "http://192.168.1.1:8080").rstrip("/")
        self.urls = [base]
        if base != "http://192.168.1.1:8080":
            self.urls.append("http://192.168.1.1:8080")

    def start(self) -> None:
        if self._running:
            return
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._running = False

    def _fetch_json(self, url: str) -> Optional[dict]:
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "GhostWatch/3.0"})
            with urllib.request.urlopen(req, timeout=1.5) as resp:
                if resp.status == 200:
                    return json.loads(resp.read().decode("utf-8", "ignore"))
        except Exception:
            return None
        return None

    def _loop(self) -> None:
        while self._running:
            if not self.vs.active:
                time.sleep(0.5)
                continue
            found = False
            for base in self.urls:
                manifest = self._fetch_json(f"{base}/api/qmdl-manifest")
                if manifest is None:
                    continue
                found = True
                cur = manifest.get("current_entry")
                entries = manifest.get("entries") or []
                warn_cnt = 0
                sev = "CLEAN"
                detail = "Rayhunter active — cellular nominal"
                if isinstance(cur, dict):
                    name = cur.get("name") or "live"
                    detail = f"Recording: {name[:22]}"
                    # Rayhunter entries may carry heuristic warning fields or report summary
                    for k in ("warnings", "high_severity", "alerts"):
                        v = cur.get(k)
                        if isinstance(v, int) and v > 0:
                            warn_cnt += v
                if warn_cnt > 0:
                    sev = "HIGH"
                    detail = f"IMSI/2G ANOMALY ({warn_cnt} alerts)!"
                with self.lock:
                    rh = self.vs.rayhunter
                    rh.connected = True
                    rh.url = base
                    rh.recording = bool(cur)
                    rh.warnings = warn_cnt
                    rh.severity = sev
                    rh.detail = detail if cur else f"Connected ({len(entries)} logs)"
                    rh.last_poll = time.monotonic()
                break
            if not found:
                with self.lock:
                    rh = self.vs.rayhunter
                    rh.connected = False
                    rh.recording = False
                    rh.severity = "OFFLINE"
                    rh.detail = "Plug Rayhunter Orbic (192.168.1.1:8080)"
            time.sleep(4.0)


class VaultEngine:
    """Evaluates TSCM Watchlist, Room Bug Sweep Delta, and Evil-Twin AP Clones."""

    def __init__(self, lock: threading.RLock):
        self.lock = lock
        self.state = VaultState()
        self.room_base: Set[str] = set()
        self.ssid_ouis: Dict[str, str] = {}
        self.rayhunter = OrbicRayhunterPoller(self.state, lock)

    def start(self) -> None:
        self.rayhunter.start()

    def stop(self) -> None:
        self.rayhunter.stop()

    def lock_room(self, gw: GhostWatchState) -> int:
        self.room_base = {e.mac.upper() for e in gw.emitters}
        self.state.room_locked = True
        self.state.room_base_cnt = len(self.room_base)
        self.state.sweep_hits = []
        return len(self.room_base)

    def clear(self) -> None:
        self.ssid_ouis.clear()
        self.state.evil_twins.clear()
        self.state.sweep_hits.clear()

    def update(self, gw: GhostWatchState, is_ignored_fn=None) -> None:
        hits: List[VaultHit] = []
        sweep: List[VaultHit] = []
        twins: List[Tuple[str, str, str]] = list(self.state.evil_twins)
        seen_twin_ssids = {t[0] for t in twins}

        for em in gw.emitters:
            if is_ignored_fn and is_ignored_fn(em.mac):
                continue
            tag, conf = classify_tscm(em)
            if tag:
                hits.append(VaultHit(tag=tag, label=em.label, mac=em.mac, channel=em.channel, rssi=em.rssi, conf=conf))

            if self.state.room_locked:
                mac_u = em.mac.upper()
                if mac_u not in self.room_base:
                    sweep.append(VaultHit(tag="NEW", label=em.label, mac=em.mac, channel=em.channel, rssi=em.rssi, conf=3))
                elif em.rssi >= -52:
                    sweep.append(VaultHit(tag="HOT", label=em.label, mac=em.mac, channel=em.channel, rssi=em.rssi, conf=3))

            if em.proto == "WiFi" and not em.hidden and em.label and em.label != "<hidden>":
                oui = em.mac.upper()[:8]
                prev = self.ssid_ouis.get(em.label)
                if prev is None:
                    self.ssid_ouis[em.label] = oui
                elif prev != oui and em.label not in seen_twin_ssids:
                    twins.append((em.label, prev, oui))
                    seen_twin_ssids.add(em.label)

        hits.sort(key=lambda h: (h.conf, h.rssi), reverse=True)
        self.state.tscm_hits = hits[:16]
        self.state.sweep_hits = sweep[:16]
        self.state.evil_twins = twins[:8]
