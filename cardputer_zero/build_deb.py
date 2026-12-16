#!/usr/bin/env python3
"""Pure-Python cross-platform builder for GhostWatch Cardputer Zero arm64 .deb.

Produces a standard Debian binary archive (debian-binary + control.tar.gz + data.tar.gz)
compatible with dpkg / apt / M5Stack CardputerZero AppStore on Windows, macOS, or Linux.
"""

from __future__ import annotations

import io
import json
import tarfile
import time
from pathlib import Path


def _add_bytes(tf: tarfile.TarFile, arcname: str, data: bytes, mode: int = 0o644) -> None:
    ti = tarfile.TarInfo(name=arcname)
    ti.size = len(data)
    ti.mode = mode
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "root"
    ti.mtime = int(time.time())
    tf.addfile(ti, io.BytesIO(data))


def _add_dir(tf: tarfile.TarFile, arcname: str) -> None:
    ti = tarfile.TarInfo(name=arcname)
    ti.type = tarfile.DIRTYPE
    ti.mode = 0o755
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "root"
    ti.mtime = int(time.time())
    tf.addfile(ti)


def _ar_entry(name: str, payload: bytes) -> bytes:
    header = (
        f"{name:<16}"
        f"{int(time.time()):<12}"
        f"{0:<6}"
        f"{0:<6}"
        f"{'100644':<8}"
        f"{len(payload):<10}"
        "`\n"
    ).encode("ascii")
    assert len(header) == 60
    pad = b"\n" if (len(payload) % 2 == 1) else b""
    return header + payload + pad


def build_deb() -> Path:
    root = Path(__file__).resolve().parent
    meta = json.loads((root / "app-builder.json").read_text(encoding="utf-8"))
    pkg = meta["package_name"]
    ver = meta["version"]

    out_dir = root / "build"
    out_dir.mkdir(parents=True, exist_ok=True)
    deb_path = out_dir / f"{pkg}_{ver}_arm64.deb"

    # 1. Build data.tar.gz
    data_buf = io.BytesIO()
    with tarfile.open(fileobj=data_buf, mode="w:gz", format=tarfile.GNU_FORMAT) as tf:
        for d in (
            "./usr",
            "./usr/share",
            "./usr/share/APPLaunch",
            "./usr/share/APPLaunch/apps",
            "./usr/share/APPLaunch/apps/ghostwatch",
            "./usr/share/APPLaunch/apps/ghostwatch/assets",
            "./usr/share/APPLaunch/bin",
            "./usr/share/APPLaunch/share",
            "./usr/share/APPLaunch/share/images",
            "./usr/share/APPLaunch/applications",
        ):
            _add_dir(tf, d)

        py_files = (
            "ghostwatch_cz.py",
            "gw_engine.py",
            "gw_sources.py",
            "gw_ui.py",
            "gw_vault.py",
            "gw_opsec.py",
        )
        installed_bytes = 0
        for name in py_files:
            raw = (root / name).read_bytes().replace(b"\r\n", b"\n")
            _add_bytes(tf, f"./usr/share/APPLaunch/apps/ghostwatch/{name}", raw, 0o644)
            installed_bytes += len(raw)

        for png in sorted((root / "assets").glob("*.png")):
            raw = png.read_bytes()
            _add_bytes(tf, f"./usr/share/APPLaunch/apps/ghostwatch/assets/{png.name}", raw, 0o644)
            installed_bytes += len(raw)

        icon_raw = (root / "packaging" / "icon.png").read_bytes()
        _add_bytes(tf, "./usr/share/APPLaunch/share/images/ghostwatch.png", icon_raw, 0o644)
        installed_bytes += len(icon_raw)

        launcher = (
            "#!/bin/sh\n"
            "exec python3 /usr/share/APPLaunch/apps/ghostwatch/ghostwatch_cz.py \"$@\"\n"
        ).encode("ascii")
        _add_bytes(tf, "./usr/share/APPLaunch/bin/ghostwatch", launcher, 0o755)
        installed_bytes += len(launcher)

        desktop = (
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=GhostWatch\n"
            "Comment=Hybrid RF & GNSS Anti-Spoofing Sentinel, CSI Radar & Foxhunt\n"
            "Exec=/usr/share/APPLaunch/bin/ghostwatch\n"
            "Icon=share/images/ghostwatch.png\n"
            "Terminal=false\n"
            "Categories=Security;Utility;\n"
        ).encode("utf-8")
        _add_bytes(tf, "./usr/share/APPLaunch/applications/ghostwatch.desktop", desktop, 0o644)
        installed_bytes += len(desktop)

    data_bytes = data_buf.getvalue()

    # 2. Build control.tar.gz
    installed_kb = max(1, (installed_bytes + 1023) // 1024)
    control_txt = (
        f"Package: {pkg}\n"
        f"Version: {ver}\n"
        "Architecture: arm64\n"
        "Maintainer: anubisdarkwatch <anubisdarkwatch@users.noreply.github.com>\n"
        f"Installed-Size: {installed_kb}\n"
        "Section: APPLaunch\n"
        "Priority: optional\n"
        "Homepage: https://github.com/anubisdarkwatch/GhostWatch\n"
        "Depends: python3, python3-pil, python3-numpy, python3-serial, iw, iproute2, bluez, alsa-utils\n"
        "Description: GhostWatch — Hybrid RF & GNSS Sentinel for Cardputer Zero\n"
        " Defensive Tri-Band RF & GNSS anti-spoofing sentinel, 16-ch 2.4 GHz spectrum,\n"
        " CSI perimeter tripwire with 4-path SCOPE radar, audio Geiger Foxhunt, OPSEC\n"
        " PIN/Privacy/Watch/Ignore suite, WiGLE CSV export, and ESP32-C6 Ghost Board link.\n"
    ).encode("utf-8")

    postinst_raw = (root / "packaging" / "postinst").read_bytes().replace(b"\r\n", b"\n")

    ctrl_buf = io.BytesIO()
    with tarfile.open(fileobj=ctrl_buf, mode="w:gz", format=tarfile.GNU_FORMAT) as tf:
        _add_bytes(tf, "./control", control_txt, 0o644)
        _add_bytes(tf, "./postinst", postinst_raw, 0o755)
    ctrl_bytes = ctrl_buf.getvalue()

    # 3. Assemble standard Debian ar archive
    ar_blob = (
        b"!<arch>\n"
        + _ar_entry("debian-binary", b"2.0\n")
        + _ar_entry("control.tar.gz", ctrl_bytes)
        + _ar_entry("data.tar.gz", data_bytes)
    )
    deb_path.write_bytes(ar_blob)
    print(f"Built {deb_path} ({len(ar_blob)} bytes)")
    return deb_path


if __name__ == "__main__":
    build_deb()
