#!/usr/bin/env bash
set -euo pipefail
python3 -m py_compile ghostwatch_cz.py gw_engine.py gw_sources.py gw_ui.py gw_vault.py gw_opsec.py
