#!/usr/bin/env bash
set -euo pipefail

# Quick direct installer for M5Stack Cardputer Zero (Raspberry Pi CM0 / ARM64 Debian)
APP_DIR="/usr/share/APPLaunch/apps/ghostwatch"
BIN_PATH="/usr/share/APPLaunch/bin/ghostwatch"
ICON_PATH="/usr/share/APPLaunch/share/images/ghostwatch.png"
DESKTOP_PATH="/usr/share/APPLaunch/applications/ghostwatch.desktop"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

echo "[GhostWatch] Installing system packages..."
sudo apt-get update -qq
sudo apt-get install -y -qq python3 python3-pil python3-numpy python3-serial iw iproute2 bluez alsa-utils

echo "[GhostWatch] Installing app files to ${APP_DIR}..."
sudo install -d -m 0755 "${APP_DIR}"
sudo install -m 0644 "${SCRIPT_DIR}/ghostwatch_cz.py" "${APP_DIR}/ghostwatch_cz.py"
sudo install -m 0644 "${SCRIPT_DIR}/gw_engine.py"     "${APP_DIR}/gw_engine.py"
sudo install -m 0644 "${SCRIPT_DIR}/gw_sources.py"    "${APP_DIR}/gw_sources.py"
sudo install -m 0644 "${SCRIPT_DIR}/gw_ui.py"         "${APP_DIR}/gw_ui.py"
sudo install -m 0644 "${SCRIPT_DIR}/gw_vault.py"      "${APP_DIR}/gw_vault.py"
sudo install -m 0644 "${SCRIPT_DIR}/gw_opsec.py"      "${APP_DIR}/gw_opsec.py"
if [[ -d "${SCRIPT_DIR}/assets" ]]; then
    sudo install -d -m 0755 "${APP_DIR}/assets"
    sudo install -m 0644 "${SCRIPT_DIR}/assets/"*.png "${APP_DIR}/assets/"
fi

if [[ -f "${SCRIPT_DIR}/packaging/icon.png" ]]; then
    sudo install -D -m 0644 "${SCRIPT_DIR}/packaging/icon.png" "${ICON_PATH}"
fi

sudo tee "${BIN_PATH}" >/dev/null <<'EOF'
#!/bin/sh
exec sudo -E python3 /usr/share/APPLaunch/apps/ghostwatch/ghostwatch_cz.py "$@"
EOF
sudo chmod 0755 "${BIN_PATH}"

sudo install -d -m 0755 "$(dirname "${DESKTOP_PATH}")"
sudo tee "${DESKTOP_PATH}" >/dev/null <<'EOF'
[Desktop Entry]
Type=Application
Name=GhostWatch
Comment=Hybrid RF & GNSS Anti-Spoofing Sentinel
Exec=/usr/share/APPLaunch/bin/ghostwatch
Icon=share/images/ghostwatch.png
Terminal=false
EOF

for usr in pi m5stack; do
    if id -u "${usr}" >/dev/null 2>&1; then
        for grp in video input dialout audio; do
            if getent group "${grp}" >/dev/null; then
                sudo usermod -aG "${grp}" "${usr}" || true
            fi
        done
    fi
done

echo "[GhostWatch] Installed! Launch from APPLaunch or run: ${BIN_PATH}"
