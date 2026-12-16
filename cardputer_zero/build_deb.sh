#!/usr/bin/env bash
# Build an M5Stack Cardputer Zero AppStore-compliant arm64 .deb package
# Usage: bash build_deb.sh   -> outputs build/ghostwatch_<version>_arm64.deb
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

PKG_NAME="ghostwatch"
PKG_VERSION="$(python3 -c 'import json; print(json.load(open("app-builder.json"))["version"])')"
OUT_DIR="${SCRIPT_DIR}/build"
STAGE="${OUT_DIR}/pkg_${PKG_NAME}"
DEB_PATH="${OUT_DIR}/${PKG_NAME}_${PKG_VERSION}_arm64.deb"

rm -rf "$STAGE"
mkdir -p "$STAGE/DEBIAN" \
         "$STAGE/usr/share/APPLaunch/apps/ghostwatch/assets" \
         "$STAGE/usr/share/APPLaunch/bin" \
         "$STAGE/usr/share/APPLaunch/share/images" \
         "$STAGE/usr/share/APPLaunch/applications"

# Syntax check all Python modules
python3 -m py_compile ghostwatch_cz.py gw_engine.py gw_sources.py gw_ui.py gw_vault.py gw_opsec.py

# Stage application files
install -m 0644 ghostwatch_cz.py "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
install -m 0644 gw_engine.py     "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
install -m 0644 gw_sources.py    "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
install -m 0644 gw_ui.py         "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
install -m 0644 gw_vault.py      "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
install -m 0644 gw_opsec.py      "$STAGE/usr/share/APPLaunch/apps/ghostwatch/"
for png in assets/*.png; do
    [ -f "$png" ] && install -m 0644 "$png" "$STAGE/usr/share/APPLaunch/apps/ghostwatch/assets/"
done
install -m 0644 packaging/icon.png "$STAGE/usr/share/APPLaunch/share/images/ghostwatch.png"

# Launcher wrapper (runs as current user; postinst grants video/input/dialout/audio groups)
cat > "$STAGE/usr/share/APPLaunch/bin/ghostwatch" <<'EOF'
#!/bin/sh
exec python3 /usr/share/APPLaunch/apps/ghostwatch/ghostwatch_cz.py "$@"
EOF
chmod 0755 "$STAGE/usr/share/APPLaunch/bin/ghostwatch"

# APPLaunch .desktop entry (required by CardputerZero AppStore)
cat > "$STAGE/usr/share/APPLaunch/applications/ghostwatch.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=GhostWatch
Comment=Hybrid RF & GNSS Anti-Spoofing Sentinel, CSI Radar & Foxhunt
Exec=/usr/share/APPLaunch/bin/ghostwatch
Icon=share/images/ghostwatch.png
Terminal=false
Categories=Security;Utility;
EOF

# DEBIAN/control
cat > "$STAGE/DEBIAN/control" <<EOF
Package: ${PKG_NAME}
Version: ${PKG_VERSION}
Architecture: arm64
Maintainer: anubisdarkwatch <anubisdarkwatch@users.noreply.github.com>
Section: APPLaunch
Priority: optional
Homepage: https://github.com/anubisdarkwatch/GhostWatch
Depends: python3, python3-pil, python3-numpy, python3-serial, iw, iproute2, bluez, alsa-utils
Description: GhostWatch — Hybrid RF & GNSS Sentinel for Cardputer Zero
 Defensive Tri-Band RF & GNSS anti-spoofing sentinel, 16-ch 2.4 GHz spectrum,
 CSI perimeter tripwire with 4-path SCOPE radar, audio Geiger Foxhunt, OPSEC
 PIN/Privacy/Watch/Ignore suite, WiGLE CSV export, and ESP32-C6 Ghost Board link.
EOF

# DEBIAN/postinst
install -m 0755 packaging/postinst "$STAGE/DEBIAN/postinst"

# Build .deb
dpkg-deb --root-owner-group --build "$STAGE" "$DEB_PATH"

echo "Built: $DEB_PATH"
dpkg-deb -I "$DEB_PATH"
dpkg-deb -c "$DEB_PATH"
