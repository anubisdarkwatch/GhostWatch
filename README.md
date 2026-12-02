# GhostWatch — Tri-Band RF & GNSS Anti-Spoofing Sentinel

> **1-Click Browser Web Flasher & Field Guide:** https://anubisdarkwatch.github.io/GhostWatch/

Custom **ESP-IDF (ESP32-C6)** + **Flipper Zero** defensive counter-surveillance suite built specifically for the **Rabbit-Labs SpookyESP (RL Ghost Board)** + **Rabbit-Labs Quectel LC86L GPS/GNSS Module**.

Unlike standard wardriving firmwares that blindly trust GPS to tag Wi-Fi networks, **GhostWatch inverts the model**: it fuses the ESP32-C6's **Wi-Fi 6 (+ CSI)**, **BLE 5**, and **IEEE 802.15.4 (16-ch 2.4 GHz ED)** with the Flipper Zero's **CC1101 Sub-GHz radio** to **audit whether your GNSS receiver is being spoofed, replayed, or jammed**, detect covert streaming cameras & following trackers, guard rooms with a Wi-Fi CSI tripwire, and verify indoor location via saved RF Fingerprint Zones.

---

## How the 6-Sensor Threat Fusion Works

1. **RF-Anchor Corroboration (`ALERT_RF_ANCHOR_SPOOF` / `ALERT_GPS_FROZEN_REPLAY`)**
   - Passively collects ambient **Wi-Fi BSSIDs (including Wi-Fi 6 HE)** and **IEEE 802.15.4 PAN IDs** into a rolling landmark table.
   - If your GPS claims you moved >180 m while your ambient RF landmarks still have ≥55% Jaccard overlap, GhostWatch flags a high-confidence **RF-Anchor Spoof**.
   - Conversely, if your ambient RF world completely turns over (<15% overlap) while GPS stays frozen within 15 m, it flags a **GPS Replay / Freeze**.
2. **Kinematic Impossibility (`ALERT_KINEMATIC_JUMP`)**
   - Flags physically impossible Haversine step velocities (>65 m/s) or sudden altitude teleportation (>45 m/s).
3. **Uniform / Elevation-Inverted C/N0 (`ALERT_UNIFORM_SNR_SPOOF`)**
   - Parses multi-constellation `$GPGSV` / `$GLGSV` / `$GBGSV` / `$GAGSV` skyplots. Real satellites near the horizon (<25°) are significantly weaker than zenith satellites (>55°). Low-cost single-antenna SDR spoofers transmit all PRNs at flat power (`σ < 2.2 dB-Hz`), triggering an immediate SDR spoof alert.
4. **UTC vs. Monotonic Clock Drift (`ALERT_CLOCK_JUMP`)**
   - Compares NMEA UTC timestamps against the ESP32-C6's hardware microsecond timer to catch replay loops and clock jumps.
5. **Constellation Divergence & L1 Collapse (`ALERT_CONSTELLATION_DRP`)**
   - Detects sudden L1 C/N0 drops (>9 dB-Hz) and single-constellation GPS-only takeovers where GLONASS/BeiDou suddenly vanish.
6. **2.4 GHz Broadband Jamming (`ALERT_RF_24G_JAMMING`)**
   - Sweeps all **16 IEEE 802.15.4 channels (Ch 11–26, 2405–2480 MHz)** using native hardware Energy Detection (`esp_ieee802154_energy_detect`) against a slow adaptive noise baseline.

---

## Flipper Zero Companion App (`flipper_app/ghostwatch`)

Automatically enables **5V on GPIO** on launch (restoring your prior state on exit) and provides a 7-page HUD over UART (`USART 13/14` or `LPUART 15/16` @ `115200`):

1. **`1/7 SENTINEL`** — Live threat score bar, GNSS SV/SNR, RF anchor overlap, and active RF Fingerprint Zone match.
2. **`2/7 2.4G SPEC`** — Live 16-channel 2.4 GHz spectrum analyzer (Ch 11–26) with adaptive baseline ticks.
3. **`3/7 SKYPLOT`** — Live mini polar GNSS radar + one-click **`OK`** to save your current room as an **RF Fingerprint Zone** (GPS-free indoor verification & cold-boot spoof trap).
4. **`4/7 TRI-BAND`** — Passively sweeps Flipper Zero's internal **CC1101 Sub-GHz radio** (315 / 433.92 / 868.35 / 915 MHz) alongside **L1 GNSS (1575 MHz)** and **2.4 GHz ED** on one screen.
5. **`5/7 CSI SENTRY`** — Armable **Wi-Fi 6 CSI Perimeter Tripwire** (5 s exit delay, live motion sparkline, Flipper vibration/LED breach alerts, and MicroSD breach logging).
6. **`6/7 FOXHUNT`** — **Hidden Streaming Camera Detector** (Wi-Fi data cadence + camera OUIs + hidden SSIDs) and **2 Hz Audio Piezo Geiger Counter** foxhunt for cameras & BLE trackers.
7. **`7/7 CONTROL`** — Toggle SoftAP stealth mode, cycle LEDs, run indoor spoof/jam/drone simulators, save RF zones, arm CSI Sentry, or switch UART ports.

---

## 3x Onboard RGB Threat Gauge (WS2812B)

| LED | Role | Colors |
| :--- | :--- | :--- |
| **LED 0** | GNSS Sky & Kinematics | Blue pulse = acquiring · Green = clean fix · Amber = SNR/constellation drop · Red strobe = spoof/jump |
| **LED 1** | RF Anchor Corroboration | Cyan = learning anchors · Green = corroborated · Red strobe = GPS vs. RF anchor mismatch |
| **LED 2** | 2.4 GHz ED Noise Floor | Green = nominal floor · Amber = congested · Magenta/Red strobe = broadband jamming surge |

---

## Build & Flash (ESP-IDF v5.x / v6.1)

```powershell
# Load your ESP-IDF environment first, then:
cd GhostWatch
idf.py set-target esp32c6
idf.py build
idf.py -p COMx flash monitor
```

> **Tip (Bootloader mode):** If flashing over USB-C doesn't auto-reset, hold **BOOT** on the SpookyESP / Ghost Board while plugging in USB-C, release **BOOT**, then run `idf.py -p COMx flash`.

---

## Wiring & Runtime Pin Remapping (No Recompile Needed!)

Default pins are configurable in `idf.py menuconfig` (`GhostWatch Hardware & Threat Configuration`) **and** can be changed live over Serial CLI (saved in NVS):

| Signal | RL Ghost Board GPIO | CLI Key | Notes |
| :--- | :---: | :--- | :--- |
| GPS RX (← GPS TX) | `GPIO 2` | `gps_rx` | Expansion header GPS `TX` pin (9600 bps default) |
| GPS TX (→ GPS RX) | `-1` (unused) | `gps_tx` | Optional |
| RGB LEDs (3× WS2812B) | `GPIO 10` | `led` | Use `led stealth` / `normal` / `bright` |
| MicroSD SPI CS | `GPIO 23` | `sd_cs` | Set `-1` to disable; gracefully runs RAM-only without card |
| MicroSD SPI SCK | `GPIO 19` | `sd_clk` | |
| MicroSD SPI MOSI | `GPIO 18` | `sd_mosi` | |
| MicroSD SPI MISO | `GPIO 20` | `sd_miso` | |

If your Ghost Board revision or reversible Rabbit-Labs GPS orientation uses different GPIOs, simply open a serial terminal (PC or Flipper Zero **UART Terminal** at `115200 8N1`) and run:
```text
pinout
setpin gps_rx 2
setpin gps_tx 3
save
reboot
```

---

## Tactical Web UI & Desk Demo Simulator

1. Connect your phone or laptop to Wi-Fi AP **`GhostWatch`** (password: **`ghostwatch`**).
2. Open **`http://192.168.4.1`** in your browser.
3. Click any **Spoof / Jamming Simulator** button (`Normal Walk`, `Teleport Spoof`, `Uniform-SNR Spoof`, `2.4G + L1 Jam`) — or run `sim teleport` over CLI — to watch the live polar skyplot, 16-channel ED spectrum, RGB threat LEDs, and forensic logs react in real time against your real surrounding Wi-Fi/802.15.4 anchors!
4. Run `ap off` in CLI for stealth field operation (pure passive scanning, zero Wi-Fi AP beacon).

---

## MicroSD Forensic Logs

When a FAT32 microSD card is inserted, GhostWatch automatically creates:
- `/sdcard/GHOSTWATCH/gw_0001.jsonl` — continuous telemetry snapshots (GNSS, SNR σ, Wi-Fi/802.15.4 counts, Jaccard overlap, ED delta, threat score)
- `/sdcard/GHOSTWATCH/alerts.csv` — timestamped incident log of every WARNING/CRITICAL alert
- `/sdcard/GHOSTWATCH/sentry_breaches.csv` — timestamped CSI Perimeter Tripwire breach log
