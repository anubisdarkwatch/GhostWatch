# GhostWatch for M5Stack Cardputer-Adv (ESP32-S3)

Native bare-metal **ESP-IDF** port of **GhostWatch** for the **M5Stack Cardputer-Adv** (Stamp-S3A / ESP32-S3, 240×135 ST7789V2 IPS LCD, TCA8418 I2C keyboard, ES8311 1W speaker + 3.5mm headphone jack, 14-pin EXT expansion header).

## Hybrid Architecture

- **Standalone Mode (`STDALONE`):**
  - Built-in ESP32-S3 Wi-Fi AP scanning with camera OUI & hidden-SSID scoring
  - 16-bin 2.4 GHz occupancy spectrum with startup baseline protection
  - AP-RSSI perimeter motion sentry with 5-second countdown & breach alert beep
  - Up to 8 NVS-persisted RF Fingerprint Zones (`gw_zones`)
  - ES8311 speaker + 3.5mm headphone Geiger Foxhunt clicks
  - 5 built-in indoor simulators (`walk`, `teleport`, `snr`, `jam`, `drone`)
- **C6 Board Mode (`C6 BOARD` via EXT Adapter):**
  - Auto-probes hardware **UART1 @ 115200 8N1** across `EXT 13/15`, `EXT 15/13`, `GROVE 2/1`, and `GROVE 1/2`
  - Automatically locks onto `$SS`/`$ED`/`$EB`/`$SK`/`$EX`/`$FX` telemetry from your ESP32-C6 board (zero C6 firmware changes needed)
  - Unlocks live **LC86L GNSS Polar Skyplot**, **16-ch hardware 802.15.4 ED spectrum**, **Wi-Fi 6 CSI Perimeter Sentry**, **ASTM F3411 Drone Remote ID**, and **2 Hz promiscuous Foxhunt** + full `CMD:*` control (`Sim`, `Zone Save`, `Sentry`, `Foxhunt`, `SoftAP`, `LEDs`, `Rebase`).

## Controls

| Key | Action |
|---|---|
| `1`–`7` | Jump directly to page (`SENT`, `SPEC`, `SKY`, `CSI`, `FOX`, `DRN`, `CTRL`) |
| `,` / `/` or `Fn+,` / `Fn+/` or `Tab` or `G0` | Previous / Next page |
| `;` / `.` or `Fn+;` / `Fn+.` or `K` / `J` | Move list cursor Up / Down |
| `Enter` / `Space` | Arm Sentry / Lock Foxhunt / Save Zone (Skyplot) / Toggle Control |
| `S` | Cycle indoor simulator (`off` → `walk` → `teleport` → `snr` → `jam` → `drone`) |
| `Z` | Save current RF Fingerprint Zone |
| `M` | Mute / Unmute ES8311 Geiger speaker & headphone audio |
| `R` | Recalibrate motion (CSI page) or Reset RF/GNSS baseline |
| `C` | Clear Sentry breach counter (CSI page) |
| `X` | Stop active Foxhunt lock |
| `U` | Cycle C6 Board UART pin preset (`AUTO`, `EXT 13/15`, `EXT 15/13`, `GRV 2/1`, `GRV 1/2`) |

## Flashing

- **1-Click Web Flasher:** Visit [anubisdarkwatch.github.io/GhostWatch](https://anubisdarkwatch.github.io/GhostWatch/) → **Flash Cardputer-Adv v3.0** (hold `G0` while powering on / plugging USB-C).
- **M5Launcher:** Copy `docs/firmware/ghostwatch-cardputer-adv.bin` onto your microSD card and launch it from M5Launcher.
- **CLI (`esptool`):**
  ```bash
  esptool --chip esp32s3 -p COMx -b 460800 write-flash 0x0 docs/firmware/ghostwatch-cardputer-adv-merged.bin
  ```

## Verified Hardware Pinout (Factory M5GFX / M5Unified)

- **ST7789V2 LCD (240×135, SPI3):** `SCLK=36`, `MOSI=35`, `DC=34`, `CS=37`, `RST=33`, `BL=38`
- **Internal I2C (`I2C_NUM_0`):** `SDA=8`, `SCL=9` → **TCA8418** (`0x34`, `INT=11`), **ES8311** (`0x18`)
- **ES8311 I2S (`I2S_NUM_1`):** `BCK=41`, `WS=43`, `DOUT=42`
- **C6 Board Adapter (`UART_NUM_1` @ 115200):** `EXT 13/15` (auto-swaps `15/13`, Grove `2/1`, `1/2`)
