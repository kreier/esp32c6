# Contributing to esp32c6

Thank you for contributing to **esp32c6**! This repository collects firmware sketches, documentation, and companion web tools for the **ESP32-C6 SuperMini**.

## Repository Conventions

### Adding a New Firmware Project
1. Place each standalone Arduino/ESP-IDF project in its own subdirectory under `firmware/<ProjectName>/` (e.g., `firmware/C6-Ether/C6-Ether.ino`).
2. Document the target board FQBN, partition scheme, and pin assignments (remembering **GPIO8** = WS2812 RGB LED and **GPIO9** = BOOT button).
3. Add a brief project entry to the root [README.md](README.md) and update [CHANGELOG.md](CHANGELOG.md).

### Coding Guidelines (Firmware)
- **Partition Fit:** All OTA-capable sketches must compile cleanly within the `min_spiffs` app slot (**1,966,080 bytes / 1.9 MB**).
- **Non-blocking & Coexistence Safe:** When combining Wi-Fi, BLE, and IEEE 802.15.4 on the single 2.4 GHz radio, time-slice radio operations cleanly and restore Wi-Fi STA/AP state after 802.15.4 scans.
- **No Secrets in Firmware:** Store Wi-Fi credentials exclusively in NVS (`Preferences`) via the Captive Portal or Serial config.
- **Embedded UI Budget:** Keep `PROGMEM` HTML/CSS/JS lean; place heavy visualizations, SQLite analytics, and WebUSB/WebSerial tooling in `web/` (GitHub Pages).

### Architecture Decision Records (ADRs)
Significant architectural changes (partition layouts, radio coexistence strategies, protocol parsers, storage backends) should be documented as a new numbered ADR in `docs/adr/NNNN-short-title.md`.

### Release & CI Workflow
- Pushing to `main` builds the firmware and deploys `web/` + Web Flasher artifacts to GitHub Pages.
- Pushing a version tag (`v*.*.*`) compiles the firmware, updates `CHANGELOG.md`-aligned release notes, and publishes `firmware.bin` and merged flash binaries to **GitHub Releases** for direct ESP32-C6 OTA updates.
