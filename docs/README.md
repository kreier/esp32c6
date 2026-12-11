# ESP32-C6 Hardware & Documentation Index

## ESP32-C6 SuperMini Pinout & Board Views

![ESP32-C6 SuperMini Pinout](ESP32-C6_SuperMini_pinout.png)

### Board Photos

<img src="esp32c6_SuperMini_front.jpg" alt="ESP32-C6 SuperMini Front" width="49%"> <img src="esp32c6_SuperMini_back.jpg" alt="ESP32-C6 SuperMini Back" width="49%">

### Board Illustrations

<img src="esp32-c6-super-mini-board.svg" alt="ESP32-C6 SuperMini Board Front SVG" width="49%"> <img src="esp32-c6-super-mini-board-back.svg" alt="ESP32-C6 SuperMini Board Back SVG" width="49%">

## ESP32-C6 SuperMini Pinout & Strapping Notes

| Pin | Function on SuperMini | Notes for Firmware |
| :--- | :--- | :--- |
| **GPIO8** | Onboard WS2812 RGB LED | Also a strapping pin during reset; safe to drive via `neopixelWrite(8, r, g, b)` after boot. |
| **GPIO9** | Physical **BOOT** button | Active LOW with pull-up. Hold at boot for ROM bootloader; hold **3s during runtime** in SpectraC6 to launch Wi-Fi Setup Captive Portal. |
| **USB D-/D+** | Native USB-Serial/JTAG | Enable `CDCOnBoot=cdc` so `Serial` works over the USB-C port for logs and Web Serial streaming. |
| **Flash** | 4 MB QIO/DIO | Partitioned via `min_spiffs` (App0: 1.9 MB, App1: 1.9 MB, NVS/OTAData/SPIFFS). |

## Schematics

1. **Full Schematic Sheet**
   ![Full Schematic Sheet](esp32-c6-super-mini-schematic-1-full-sheet.webp)
2. **USB-C Connector & Schottky Diode Power Path**
   ![USB-C Connector & Schottky Diode Power Path](esp32-c6-super-mini-schematic-2-usb-c-connector-schottky-diode-or-power-path.webp)
3. **TP4054 Battery Charger & Charge LED**
   ![TP4054 Battery Charger & Charge LED](esp32-c6-super-mini-schematic-3-tp4054-battery-charger-charge-led.webp)
4. **3.3V LDO, WS2812 RGB LED (GPIO8) & Blue LED (GPIO15)**
   ![3.3V LDO, WS2812 RGB LED (GPIO8) & Blue LED (GPIO15)](esp32-c6-super-mini-schematic-4-3v3-ldo-ws2812-rgb-led-gpio8-blue-led-gpio15.webp)
5. **RESET & BOOT Buttons**
   ![RESET & BOOT Buttons](esp32-c6-super-mini-schematic-5-reset-boot-buttons.webp)
6. **ESP32-C6FH4, Antenna, Crystal & 499 Ω TX**
   ![ESP32-C6FH4, Antenna, Crystal & 499 Ohm TX](esp32-c6-super-mini-schematic-6-esp32-c6fh4-antenna-crystal-499-ohm-tx.webp)
7. **H1/H2 Pin Headers & Inner Pads**
   ![H1/H2 Pin Headers & Inner Pads](esp32-c6-super-mini-schematic-7-h1-h2-pin-headers-inner-pads.webp)

## Architecture Decision Records

| ADR | Title | Status |
| :--- | :--- | :--- |
| [ADR-0001](adr/0001-dual-ui-embedded-and-github-pages.md) | Dual UI Architecture (Embedded + GitHub Pages) | Accepted |
| [ADR-0002](adr/0002-partition-scheme-min-spiffs-and-ota.md) | `min_spiffs` 1.9 MB OTA Partitioning & Dual Update Paths | Accepted |
| [ADR-0003](adr/0003-ieee802154-promiscuous-scanning.md) | Time-Multiplexed Raw IEEE 802.15.4 Promiscuous Scanning | Accepted |
| [ADR-0004](adr/0004-client-side-sqlite-persistence.md) | Client-Side SQLite Persistence on GitHub Pages | Accepted |
| [ADR-0005](adr/0005-autonomous-ram-buffering-and-passive-scanning.md) | Autonomous C6 RAM History Buffering & Passive Scanning | Accepted |
