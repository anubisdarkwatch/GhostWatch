"""GhostWatch Cardputer Zero — OPSEC Store (PIN/Duress, Watch/Ignore, Privacy, WiGLE CSV)."""

from __future__ import annotations

import csv
import json
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import List, Optional, Set, Tuple

from gw_engine import GhostWatchState


CONFIG_DIR = Path.home() / ".config" / "ghostwatch"
OPSEC_FILE = CONFIG_DIR / "opsec.json"
ZONES_FILE = CONFIG_DIR / "zones.json"


def mask_mac(mac: str, privacy: bool) -> str:
    if not privacy or not mac or len(mac) < 8:
        return mac
    return f"{mac[:8]}:XX:XX:XX"


def mask_name(name: str, privacy: bool) -> str:
    if not privacy or not name or name.startswith("<"):
        return name
    return f"{name[:3]}***"


class OpsecStore:
    """Persists Security PIN, Duress PIN, Watchlist, Ignore list, and exports WiGLE v1.4 CSV."""

    def __init__(self) -> None:
        self.pin: str = ""
        self.duress_pin: str = ""
        self.wrong_attempts: int = 0
        self.watch: List[str] = []
        self.ignore: List[str] = []
        self._watch_set: Set[str] = set()
        self._ignore_set: Set[str] = set()
        self.load()

    def load(self) -> None:
        try:
            if OPSEC_FILE.exists():
                data = json.loads(OPSEC_FILE.read_text(encoding="utf-8"))
                self.pin = str(data.get("pin", ""))[:4]
                self.duress_pin = str(data.get("duress_pin", ""))[:4]
                self.watch = [str(m).upper() for m in data.get("watch", [])][:16]
                self.ignore = [str(m).upper() for m in data.get("ignore", [])][:32]
                self._watch_set = set(self.watch)
                self._ignore_set = set(self.ignore)
        except Exception:
            pass

    def save(self) -> None:
        try:
            CONFIG_DIR.mkdir(parents=True, exist_ok=True)
            OPSEC_FILE.write_text(
                json.dumps(
                    {
                        "pin": self.pin,
                        "duress_pin": self.duress_pin,
                        "watch": self.watch,
                        "ignore": self.ignore,
                    },
                    indent=2,
                ),
                encoding="utf-8",
            )
        except Exception:
            pass

    @property
    def pin_enabled(self) -> bool:
        return len(self.pin) == 4

    @property
    def duress_enabled(self) -> bool:
        return len(self.duress_pin) == 4

    def set_pin(self, pin4: str) -> None:
        if len(pin4) == 4 and pin4.isdigit():
            self.pin = pin4
            self.wrong_attempts = 0
            self.save()

    def set_duress_pin(self, pin4: str) -> None:
        if len(pin4) == 4 and pin4.isdigit():
            self.duress_pin = pin4
            self.save()

    def clear_pins(self) -> None:
        self.pin = ""
        self.duress_pin = ""
        self.wrong_attempts = 0
        self.save()

    def duress_wipe(self) -> None:
        """Silent wipe: erase saved RF Zones, Watch/Ignore lists, and local WiGLE logs."""
        self.watch.clear()
        self.ignore.clear()
        self._watch_set.clear()
        self._ignore_set.clear()
        self.wrong_attempts = 0
        self.save()
        try:
            if ZONES_FILE.exists():
                ZONES_FILE.unlink()
        except Exception:
            pass
        try:
            for p in Path.home().glob("ghostwatch_wigle_*.csv"):
                p.unlink()
        except Exception:
            pass

    def check_pin(self, entered: str) -> str:
        """Returns 'OK', 'DURESS', 'AUTOWIPE', or 'WRONG'."""
        if not self.pin_enabled:
            return "OK"
        if self.duress_enabled and entered == self.duress_pin:
            self.duress_wipe()
            return "DURESS"
        if entered == self.pin:
            self.wrong_attempts = 0
            return "OK"
        self.wrong_attempts += 1
        if self.wrong_attempts >= 10:
            self.duress_wipe()
            return "AUTOWIPE"
        return "WRONG"

    def toggle_watch(self, mac: str) -> bool:
        m = mac.upper()
        if m in self._watch_set:
            self._watch_set.remove(m)
            self.watch = [x for x in self.watch if x != m]
            self.save()
            return False
        self.watch.append(m)
        self.watch = self.watch[-16:]
        self._watch_set = set(self.watch)
        self.save()
        return True

    def is_watched(self, mac: str) -> bool:
        return mac.upper() in self._watch_set

    def toggle_ignore(self, mac: str) -> bool:
        m = mac.upper()
        if m in self._ignore_set:
            self._ignore_set.remove(m)
            self.ignore = [x for x in self.ignore if x != m]
            self.save()
            return False
        self.ignore.append(m)
        self.ignore = self.ignore[-32:]
        self._ignore_set = set(self.ignore)
        self.save()
        return True

    def is_ignored(self, mac: str) -> bool:
        return mac.upper() in self._ignore_set

    def export_wigle_csv(self, st: GhostWatchState) -> Tuple[Optional[Path], int]:
        """Export current observed Wi-Fi & BLE emitters to a WiGLE v1.4 CSV file."""
        now_utc = datetime.now(timezone.utc)
        fname = f"ghostwatch_wigle_{now_utc.strftime('%Y%m%d_%H%M%S')}.csv"
        out_path = Path.home() / fname
        ts_str = now_utc.strftime("%Y-%m-%d %H:%M:%S")
        lat = f"{st.lat:.6f}" if st.has_fix else "0.000000"
        lon = f"{st.lon:.6f}" if st.has_fix else "0.000000"
        alt = f"{st.alt_m:.1f}" if st.has_fix else "0.0"

        rows = 0
        try:
            with out_path.open("w", newline="", encoding="utf-8") as f:
                f.write(
                    "WigleWifi-1.4,appRelease=3.0,model=CardputerZero,release=3.0,"
                    "device=GhostWatch,display=320x170,board=RPi-CM0,brand=AnubisDarkwatch\n"
                )
                w = csv.writer(f)
                w.writerow([
                    "MAC", "SSID", "AuthMode", "FirstSeen", "Channel", "RSSI",
                    "CurrentLatitude", "CurrentLongitude", "AltitudeMeters",
                    "AccuracyMeters", "Type",
                ])
                for em in st.emitters:
                    if self.is_ignored(em.mac):
                        continue
                    ssid = "" if em.hidden or em.label == "<hidden>" else em.label
                    kind = "WIFI" if em.proto == "WiFi" else "BLE"
                    auth = "[ESS]" if kind == "WIFI" else "[BLE]"
                    w.writerow([
                        em.mac.upper(), ssid, auth, ts_str, em.channel, em.rssi,
                        lat, lon, alt, "10.0", kind,
                    ])
                    rows += 1
            return out_path, rows
        except Exception:
            return None, 0
