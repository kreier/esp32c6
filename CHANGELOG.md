# Changelog

All notable changes to this repository and the **SpectraC6** firmware/web studio are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.4.0] - 2026-12-11

### Changed
- Renamed repository references, OTA URLs, and GitHub Pages links from `esp32-c6` to `esp32c6` across firmware, web studio, workflows, and documentation.
- Updated `docs/README.md` with ESP32-C6 SuperMini pinout diagram, board photos, SVG illustrations, and full schematic sheets.

## [0.3.0] - 2026-12-03

### Added
- **Autonomous C6 RAM History Buffering (~70 KB static buffers, zero PC needed):**
  - **10-Minute Channel Congestion (`1,008` slots = 7 days):** Averages Wi-Fi CH 1–13 APs and 802.15.4 CH 11–26 activity every 10 minutes.
  - **10-Minute Environmental Sensor Averages (`1,008` slots):** Averages Xiaomi/Qingping/PVVX temperature, humidity, battery, and RSSI 6×/hour.
  - **Daily Battery Averages (`256` slots):** Tracks daily mean battery percentage per sensor on both C6 and SQLite.
  - **Unique Wi-Fi (`128`) & 802.15.4 (`64`) Registries:** Stores one entry per station/node showing `Live` vs. `Last Seen`, peak RSSI, and sighting/packet counts.
  - **SNTP UTC Time Sync:** Synchronizes wall-clock epoch timestamps when connected to LAN Wi-Fi (`configTime`), with relative uptime reconstruction offline.
  - Streamed JSON endpoints `/api/history`, updated `/api/export` (full snapshot + C6 history), and USB Serial `HIST` / `ACTIVE` commands.
- **Passive-by-Default Eco Scanning (`/api/mode`):**
  - Background scans use passive Wi-Fi (`passive=true`) and passive BLE (`setActiveScan(false)`) to eliminate probe/scan-request RF pollution while still receiving environmental sensor broadcasts; **Scan Now (Active)** triggers on-demand active scans for `SCAN_RSP` names and extra UUIDs.
- **Richer BLE Telemetry:**
  - Reports BLE PHY (`1M`, `2M`, `Coded`), PDU class (`Legacy`, `Extended`, `Periodic`), advertising event type, address type (`Public` vs `Random`), TX power, GAP appearance, and Service UUIDs.
- **SpectraC6 Studio Updates (`web/`):**
  - **Custom Sensor Names:** Rename any environmental sensor MAC (`sensor_aliases` table in SQLite), displayed across Live cards, BLE table, dropdowns, and charts.
  - **SQLite Size & Storage Metrics:** Displays exact `.sqlite` byte size, `page_count × page_size`, free pages, and per-table counts.
  - **10-Min Channel Congestion & Daily Battery Views** + **Sync C6 History** button (HTTP and USB Serial).
- **ADR-0005:** Documented autonomous RAM buffering and passive-by-default scanning.

## [0.2.0] - 2026-12-03

### Added
- **IEEE 802.15.4 Scanning (Zigbee & Thread/Matter):**
  - Time-multiplexed promiscuous capture across 802.15.4 channels 11–26 using native `esp_ieee802154` driver APIs.
  - Frame classification distinguishing **Zigbee** (beacons, NWK/data, MAC commands) vs. **Thread / Matter** (Enhanced Beacons, IEEE 802.15.4-2015 frames, PAN ID, source/destination short & extended addresses, RSSI, LQI, and per-channel activity counts).
- **Onboard RGB LED Status Indicator (GPIO8):**
  - Visualizes radio state in real time: Cyan (Wi-Fi scan), Blue (BLE scan), Magenta (Zigbee/Thread 802.15.4 scan), Green (Connected/Idle), Amber (Captive Portal), White/Yellow (OTA update), Red (Error).
- **BOOT Button Long-Press Config Mode (GPIO9):**
  - Holding BOOT for 3 seconds triggers Captive Portal Wi-Fi Setup Mode (`C6-Spectrum-Setup`) and persists clean reboot into AP mode.
- **Large OTA Partition & Self-Updating Firmware:**
  - Standardized on `min_spiffs` (1.9 MB × 2 OTA partitions) via `PartitionScheme=min_spiffs`.
  - Added `/api/ota/github` endpoint and **"Update Firmware"** dashboard button that fetches and flashes the latest release binary over HTTPS directly from GitHub Releases (`HTTPUpdate` + `WiFiClientSecure`).
  - Added `/api/ota/upload` endpoint for manual `.bin` upload fallback.
  - Added `/api/version` and `/api/export` JSON endpoints with CORS (`Access-Control-Allow-Origin: *`) and Private Network Access headers.
  - Added **Web Serial JSON streaming** (`SCAN` / `JSON` commands over USB CDC) so GitHub Pages can ingest live scans directly over USB without Mixed Content issues.
- **SpectraC6 Studio on GitHub Pages (`web/`):**
  - Rich multi-protocol dashboard (Wi-Fi 1–13 & 802.15.4 CH 11–26 visualizations, protocol breakdowns, Zigbee/Thread/Matter device table, Xiaomi/Qingping/ATC environmental cards).
  - **Browser-side SQLite (`sql.js` + IndexedDB)** database recording historical Wi-Fi AP sightings (`first_seen`, `last_seen`, `max_rssi`, `seen_count`) and historical Xiaomi/Qingping/ATC temperature, humidity, and battery readings with interactive charts and `.sqlite` / CSV export.
  - **USB Web Flasher** powered by `esp-web-tools` (`manifest.json`) integrated directly into the site.
- **Repository Framework & CI/CD:**
  - Added `CHANGELOG.md`, `CONTRIBUTING.md`, hardware guide (`docs/README.md`), and Architecture Decision Records (`docs/adr/0001`–`0004`).
  - Added GitHub Actions workflow to compile ESP32-C6 firmware (`min_spiffs`), attach binaries to GitHub Releases, generate `esp-web-tools` manifest, and deploy SpectraC6 Studio to GitHub Pages.

### Fixed
- Corrected `README.md` hardware target description from ESP32-C5 to **ESP32-C6 SuperMini** (2.4 GHz Wi-Fi 6, BLE 5.3, IEEE 802.15.4).

## [0.1.0] - 2026-12-03

### Added
- Initial **SpectraC6** (`firmware/C6-Ether/C6-Ether.ino`) sketch for ESP32-C6 SuperMini (~1.49 MB build).
- 2.4 GHz Wi-Fi (CH 1–13) and active BLE 4.x/5.x scanning with Xiaomi MiBeacon (`0xFE95`), Qingping (`0xFDCD`), and PVVX/ATC (`0x181A`) sensor decoding.
- Embedded dark-mode dashboard and NVS-backed Captive Portal Wi-Fi setup (`http://c6-scanner.local/`).
