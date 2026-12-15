#!/usr/bin/env bash
set -euo pipefail

install -D -m 0644 ghostwatch_cz.py "$STAGE$APP_INSTALL_DIR/ghostwatch_cz.py"
install -D -m 0644 gw_engine.py     "$STAGE$APP_INSTALL_DIR/gw_engine.py"
install -D -m 0644 gw_sources.py    "$STAGE$APP_INSTALL_DIR/gw_sources.py"
install -D -m 0644 gw_ui.py         "$STAGE$APP_INSTALL_DIR/gw_ui.py"
install -D -m 0644 gw_vault.py      "$STAGE$APP_INSTALL_DIR/gw_vault.py"
install -D -m 0644 gw_opsec.py      "$STAGE$APP_INSTALL_DIR/gw_opsec.py"
for png in assets/*.png; do
    [ -f "$png" ] && install -D -m 0644 "$png" "$STAGE$APP_INSTALL_DIR/$png"
done

tmp=$(mktemp)
cat >"$tmp" <<'EOF'
#!/bin/sh
exec sudo -E python3 /usr/share/APPLaunch/apps/ghostwatch/ghostwatch_cz.py "$@"
EOF
install -D -m 0755 "$tmp" "$STAGE$INSTALL_PREFIX/bin/ghostwatch"
rm -f "$tmp"
chmod 0755 "$STAGE$INSTALL_PREFIX/bin/ghostwatch"
