# GhostWatch for M5Stack Cardputer Zero

**GhostWatch** is a defensive, hybrid RF & GNSS Anti-Spoofing Sentinel built natively for the **M5Stack Cardputer Zero** (320×170 ST7789V `/dev/fb0` display, 46-key TCA8418 `evdev` keyboard, 1W ALSA speaker).

## Hybrid Architecture

- **Standalone Mode (Stock Cardputer Zero — Zero Extra Hardware):**
  - Passive Linux Wi-Fi (`iw`) & Bluetooth (`bluetoothctl`) emitter scanning
  - Hidden Wi-Fi streaming camera heuristics (camera OUI + hidden SSID + close-range RSSI scoring)
  - Audio Geiger RSSI Foxhunt on the built-in 1W speaker (`aplay`)
  - Persistent RF Fingerprint Zones (`~/.config/ghostwatch/zones.json`, up to 8 zones)
  - 16-bin 2.4 GHz occupancy spectrum + AP-RSSI perimeter motion tripwire
  - Persistent BLE tracker monitoring (`AirTag`, `Tile`, `SmartTag`, `FMDN`)
  - Optional USB / Grove UART NMEA GPS auto-detection (9600 bps)
  - 5 built-in indoor simulators (`walk`, `teleport`, `snr`, `jam`, `drone`)
- **Ghost Board Mode (Plug in an ESP32-C6 Ghost Board via USB-C or Grove UART):**
  - Auto-detects `$SS`/`$ED`/`$EB`/`$SK`/`$EX`/`$FX` telemetry at 115200 bps
  - Unlocks live Wi-Fi 6 CSI Perimeter Motion Radar, 16-ch IEEE 802.15.4 2.4 GHz Energy Spectrum, LC86L multi-constellation GNSS Skyplot, and ASTM F3411 BLE 5 Drone Remote ID
  - Full two-way command control (`CMD:SIM:*`, `CMD:SENTRY:*`, `CMD:ZONE:SAVE`, `CMD:FOX:*`, `CMD:AP:*`, `CMD:LED:*`)

## 7-Page Tactical HUD & Controls

| Page | View | Key Shortcuts |
|---|---|---|
| `1` | **SENTINEL** — Threat score, 6-sensor fusion bars, summary | `S` Cycle Sim, `Z` Save RF Zone |
| `2` | **2.4G SPEC** — 16-channel 2.4 GHz spectrum + adaptive baseline | `S` Cycle Sim, `R` Reset Baseline |
| `3` | **SKYPLOT** — Multi-constellation GNSS polar radar + RF Zone Anchor | `Enter`/`Z` Save RF Zone, `S` Sim |
| `4` | **CSI SENTRY** — Motion sparkline + 5s countdown perimeter tripwire | `Enter` Arm/Disarm, `R` Recal, `C` Clear |
| `5` | **FOXHUNT** — Live Geiger RSSI bar + camera/emitter suspect list | `Up`/`Down` Select, `Enter` Lock, `M` Mute, `X` Stop |
| `6` | **DRONE/SHAD** — ASTM F3411 Drone RID & RF Shadow trackers | `Up`/`Down` Select, `Enter` Lock Foxhunt |
| `7` | **CONTROL** — Sim, Zones, Sentry, Geiger Audio, Ghost Board AP/LED | `Up`/`Down` Move, `Enter` Toggle/Run |

Global keys: `1`–`7` jump to page, `Left`/`Right` or `Tab` switch pages, `Q`/`Esc` quit.

## Quick Install on Cardputer Zero (via SSH)

```bash
git clone https://github.com/anubisdarkwatch/GhostWatch.git
cd GhostWatch/cardputer_zero
bash install.sh
```

Or run directly without installing into APPLaunch:

```bash
sudo python3 ghostwatch_cz.py
```

## Desktop Preview & App Store Screenshots

```bash
python3 ghostwatch_cz.py --preview
python3 ghostwatch_cz.py --screenshots screenshots
```

## Building the `.deb` & Publishing to Cardputer Zero App Store

This directory includes `app-builder.json` and `packaging/` ready for [CardputerZero/AppBuilder](https://github.com/CardputerZero/AppBuilder):

1. Build the ARM64 `.deb` using `CardputerZero/AppBuilder` GitHub Actions (`Repository URL: https://github.com/anubisdarkwatch/GhostWatch.git`).
2. Publish via `czdev publish` or [dev.cardputer.cc](https://dev.cardputer.cc) using `cardputer_zero/app-builder.json`, the `.deb` artifact, and a short video of GhostWatch running on your Cardputer Zero.
