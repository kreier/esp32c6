# esp32c6

![GitHub License](https://img.shields.io/github/license/kreier/esp32c6)
![GitHub Release](https://img.shields.io/github/v/release/kreier/esp32c6)
[![Build & Deploy Pages](https://github.com/kreier/esp32-c6/actions/workflows/pages-and-firmware.yml/badge.svg)](https://github.com/kreier/esp32-c6/actions/workflows/pages-and-firmware.yml)

Projects, firmware, and tools for the **ESP32-C6 SuperMini** (RISC-V single-core 2.4 GHz multi-protocol SoC: **Wi-Fi 6 / 802.11ax**, **Bluetooth LE 5.3**, and **IEEE 802.15.4** for **Zigbee** and **Thread / Matter**).

![pinout](docs/ESP32-C6_SuperMini_pinout.png)

🌐 **Rich Web Studio, SQLite History & USB Flasher:** [https://kreier.github.io/esp32-c6/](https://kreier.github.io/esp32-c6/)

---

## Hardware Target: ESP32-C6 SuperMini

| Feature | Specification |
| :--- | :--- |
| **MCU** | ESP32-C6FN4 / ESP32-C6FH4 (32-bit RISC-V @ 160 MHz) |
| **Memory** | 512 KB HP SRAM, 4 MB Embedded Flash |
| **Radios (2.4 GHz)** | Wi-Fi 6 (802.11ax), BLE 5.3, IEEE 802.15.4 (Zigbee 3.0 / Thread / Matter) |
| **Onboard RGB LED** | **GPIO8** (WS2812 / NeoPixel addressable LED) |
| **BOOT Button** | **GPIO9** (Active LOW, internal pull-up) |
| **USB Interface** | Native USB Serial/JTAG (`CDC on Boot` enabled) |
| **Partition Scheme** | `min_spiffs` — Minimal SPIFFS (**1.9 MB × 2 OTA** app slots, 128 KB SPIFFS) |

<img src="docs/esp32c6_SuperMini_front.jpg" width="49%"> <img src="docs/esp32c6_SuperMini_back.jpg" width="49%">

---

## Projects

### 1. SpectraC6 (`firmware/C6-Ether/`)

**SpectraC6** is a standalone 2.4 GHz multi-protocol spectrum & device monitor running directly on an ESP32-C6 SuperMini.

- **Wi-Fi 6 / 4 / Legacy Scanner (CH 1–13):** Measures per-channel congestion, RSSI, SSID, BSSID, and PHY generation (`802.11ax` / `n` / `g` / `b`).
- **BLE 5.x / 4.x Scanner:** Identifies vendors, continuity/beacon payloads (Apple Continuity, Samsung, Google Fast Pair, Microsoft CDP), and decodes environmental sensor advertisements (**Xiaomi MiBeacon `0xFE95`**, **Qingping `0xFDCD`**, **PVVX/ATC `0x181A`** temperature, humidity, and battery).
- **IEEE 802.15.4 Scanner (CH 11–26):** Time-multiplexed promiscuous radio capture classifying **Zigbee** (PAN ID, Beacon/Coordinator/Data/MAC Cmd frames, LQI, RSSI) and **Thread / Matter** (IEEE 802.15.4 enhanced beacons, Thread MLE/Mesh frames, channel energy).
- **RGB LED Status Indicator (GPIO8):**
  - **Cyan:** Wi-Fi scanning
  - **Blue:** BLE scanning
  - **Magenta / Purple:** IEEE 802.15.4 (Zigbee / Thread / Matter) scanning
  - **Green:** Idle / Connected (LAN mode)
  - **Amber (pulsing):** Wi-Fi Captive Portal / Setup AP mode
  - **White / Yellow:** OTA Firmware Update in progress
  - **Red:** Error / OTA failure
- **BOOT Button Config Mode (GPIO9):** Hold the physical **BOOT** button for **3 seconds** at any time (or hold during boot) to enter **Captive Portal Wi-Fi Setup Mode** (`C6-Spectrum-Setup` at `192.168.4.1`) without needing to reflash.
- **Dual Web Interface:**
  1. **Embedded Dashboard** at `http://c6-scanner.local/` (works offline/standalone directly from the ESP32-C6).
  2. **SpectraC6 Studio (GitHub Pages)** at [kreier.github.io/esp32-c6](https://kreier.github.io/esp32-c6/) with:
     - **SQLite (`sql.js` + IndexedDB)** local database storing Wi-Fi AP history (`first_seen`, `last_seen`, peak RSSI) and Xiaomi/Qingping/ATC environmental sensor time-series (temperature, humidity, battery charts).
     - **USB Web Flasher** (`esp-web-tools`) to flash the latest release directly from Chrome/Edge.
     - **Live Web Serial Bridge**, **Direct LAN HTTP Polling**, and **JSON Export/Import**.
- **Over-The-Air (OTA) Updates:**
  - Built with the `min_spiffs` **1.9 MB OTA** partition scheme.
  - One-click **"Update Firmware"** button on the ESP32-C6 web portal downloads and flashes the latest release binary directly from GitHub Releases over HTTPS (plus manual `.bin` upload fallback).

---

## Repository Structure

```text
esp32-c6/
├── .github/workflows/       # CI: compile firmware, publish GitHub Releases & Pages
├── docs/
│   ├── README.md            # Hardware & architecture overview
│   └── adr/                 # Architecture Decision Records (ADRs)
├── firmware/
│   └── C6-Ether/            # SpectraC6 station firmware (Arduino / ESP-IDF 5.x)
│       └── C6-Ether.ino
├── web/                     # GitHub Pages rich UI (SpectraC6 Studio + SQLite + Flasher)
├── CHANGELOG.md             # Version history (Keep a Changelog)
├── CONTRIBUTING.md          # Contribution & new-project guidelines
├── LICENSE                  # MIT License
└── README.md                # This file
```

---

## Quick Start

### Option A: Flash via Browser (USB Web Flasher)
1. Open [https://kreier.github.io/esp32-c6/](https://kreier.github.io/esp32-c6/) in Chrome or Edge.
2. Connect your ESP32-C6 SuperMini via USB-C.
3. Click **Install SpectraC6 Firmware** under the **USB Flasher** tab.

### Option B: Build & Flash with `arduino-cli`
Requires `esp32:esp32` Arduino Core **v3.x** (ESP-IDF 5.x based):

```bash
arduino-cli compile \
  --fqbn "esp32:esp32:esp32c6:CDCOnBoot=cdc,PartitionScheme=min_spiffs,FlashSize=4M" \
  --output-dir build \
  firmware/C6-Ether

arduino-cli upload \
  -p /dev/ttyACM0 \
  --fqbn "esp32:esp32:esp32c6:CDCOnBoot=cdc,PartitionScheme=min_spiffs,FlashSize=4M" \
  firmware/C6-Ether
```

### Option C: First-Time Wi-Fi Setup & OTA Updates
1. On first boot (or after holding **BOOT / GPIO9** for 3 seconds), connect to the Wi-Fi AP **`C6-Spectrum-Setup`**.
2. Open `http://192.168.4.1` and enter your 2.4 GHz Wi-Fi credentials.
3. Once connected to your LAN, open `http://c6-scanner.local/`.
4. Use **Update Firmware** in the dashboard to pull future releases directly from GitHub Releases via OTA.

---

## Architecture Decision Records (ADRs)

- [ADR-0001: Dual UI Architecture (Embedded + GitHub Pages)](docs/adr/0001-dual-ui-embedded-and-github-pages.md)
- [ADR-0002: `min_spiffs` 1.9 MB OTA Partitioning & Dual Update Paths](docs/adr/0002-partition-scheme-min-spiffs-and-ota.md)
- [ADR-0003: Time-Multiplexed Raw IEEE 802.15.4 Promiscuous Scanning](docs/adr/0003-ieee802154-promiscuous-scanning.md)
- [ADR-0004: Client-Side SQLite Persistence on GitHub Pages](docs/adr/0004-client-side-sqlite-persistence.md)
- [ADR-0005: Autonomous C6 RAM History Buffering & Passive Scanning](docs/adr/0005-autonomous-ram-buffering-and-passive-scanning.md)

## License

[MIT License](LICENSE) &copy; 2026 Matthias Kreier
