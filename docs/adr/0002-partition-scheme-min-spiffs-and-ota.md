# ADR-0002: `min_spiffs` 1.9 MB OTA Partitioning and Dual Firmware Update Paths

- **Status:** Accepted
- **Date:** 2026-12-03

## Context

The ESP32-C6 SuperMini ships with 4 MB of flash. The default ESP32 partition scheme allocates ~1.25 MB per OTA app slot (`default.csv`), which was already exceeded by `v0.1.0` (1,492,640 bytes), preventing OTA updates on default partitioning. Adding IEEE 802.15.4 scanning and TLS-based GitHub OTA further increases binary size.

## Decision

1. **Standardize on `min_spiffs` (`PartitionScheme=min_spiffs`, `FlashSize=4M`):**
   - Allocates **1,966,080 bytes (~1.9 MB)** each for `app0` and `app1` OTA slots, plus `nvs`, `otadata`, and a small `spiffs` partition.
2. **Provide Two Firmware Update Mechanisms:**
   - **Direct GitHub Releases OTA (from C6 Web Portal):** The **"Update Firmware"** button triggers `POST /api/ota/github`, where the ESP32-C6 checks GitHub Releases (`https://kreier.github.io/esp32c6/version.json` / `https://github.com/kreier/esp32c6/releases/latest/download/SpectraC6.ino.bin`) using `WiFiClientSecure` (`setInsecure()` or bundled root CA / redirect handling) and `HTTPUpdate` to flash into the inactive OTA slot and reboot.
   - **Manual `.bin` Upload OTA:** `POST /api/ota/upload` via `Update.h` for offline/LAN testing of local builds.
   - **Browser USB Web Flasher (`esp-web-tools`):** Integrated on GitHub Pages for initial provisioning (switching a device from default 1.25 MB partition table to `min_spiffs` 1.9 MB requires a one-time USB flash of bootloader + partition table + app) or recovery.

## Consequences

- **Positive:** Nearly 2 MB headroom for multi-radio stacks; zero-cable updates once `min_spiffs` is flashed.
- **Negative:** Devices previously flashed with the default 1.25 MB partition table must be flashed once over USB (via Web Flasher or `arduino-cli`) before OTA updates work.
