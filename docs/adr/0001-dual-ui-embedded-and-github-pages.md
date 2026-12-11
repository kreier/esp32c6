# ADR-0001: Dual UI Architecture (Embedded Web Portal + GitHub Pages Studio)

- **Status:** Accepted
- **Date:** 2026-12-03

## Context

The initial `v0.1.0` SpectraC6 firmware (~1.49 MB) combined Wi-Fi, BLE, WebServer, mDNS, and inline HTML/CSS/JS inside the ESP32-C6 flash. Adding IEEE 802.15.4 (Zigbee / Thread / Matter), HTTPS OTA (`WiFiClientSecure` + `HTTPUpdate`), rich visualizations, historical SQLite charts, and USB flashing directly into firmware `PROGMEM` would either exceed the 1.9 MB OTA partition limit or severely restrict UI quality.

Meanwhile, browsers on HTTPS (`https://kreier.github.io/esp32c6/`) enforce Mixed Content and Private Network Access rules when trying to `fetch()` plain HTTP LAN URLs like `http://c6-scanner.local/`.

## Decision

Adopt a **split Dual-UI architecture**:

1. **Embedded Compact Dashboard (ESP32-C6 `PROGMEM`):**
   - Lightweight zero-dependency HTML/CSS/JS served at `http://c6-scanner.local/`.
   - Provides live Wi-Fi, BLE, and Zigbee/Thread/Matter scan tables, channel chart, Wi-Fi setup portal, **"Update Firmware" (OTA)** button, **"Export JSON"** download, and a link to **SpectraC6 Studio** on GitHub Pages.
2. **SpectraC6 Studio (GitHub Pages `web/`):**
   - Rich static web application hosted at `https://kreier.github.io/esp32c6/` with full CSS, interactive charts, SQLite (`sql.js` + IndexedDB) persistence, and `esp-web-tools` USB flashing.
   - Supports **four data ingestion paths** so it works seamlessly regardless of network topology or browser security rules:
     1. **JSON Export / Import:** Export `/api/export` from the C6 dashboard and drag-and-drop/import (or paste) into GitHub Pages.
     2. **Web Serial Live Stream:** Connect the ESP32-C6 via USB-C over HTTPS (`navigator.serial`) to stream live JSON scans directly into the Studio and SQLite database.
     3. **Direct CORS HTTP Poll:** Poll `http://c6-scanner.local/api/status` (supported via `Access-Control-Allow-Origin: *` and `Access-Control-Allow-Private-Network: true`) when served over HTTP/localhost or permitted by the browser.
     4. **USB Web Flasher:** Flash release binaries directly via `esp-web-tools`.

## Consequences

- **Positive:** Firmware stays well under the 1.9 MB `min_spiffs` OTA limit; standalone operation at `c6-scanner.local` still works offline; GitHub Pages can evolve rapidly with rich UX without reflashing the chip.
- **Negative:** Two UI surfaces exist; JSON schema changes must remain backward-compatible between firmware and `web/`.
