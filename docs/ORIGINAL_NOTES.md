# NEXUS-S3 — Network Tools integration

This project bundle is the integrated NEXUS-S3 sketch for ESP32-S3 N16R8 + 2.8-inch ILI9341 touch TFT. The app drawer now includes **Network Tools**, which opens a dedicated launcher for the new modules.

## Added tools

| Module | Function |
|---|---|
| Wi-Fi Scanner | Nearby AP list with SSID, RSSI, channel, security and details. It no longer disconnects the saved Wi-Fi link just to scan. |
| WPS Scanner | Detects APs advertising WPS. Detection only; no PIN attempts. Uses the ESP-IDF scan records directly. |
| LAN / ARP Scanner | Lists responding hosts on the currently connected local subnet. ARP requests stay on the local network. |
| Deauth Monitor | Displays the existing passive PWN engine alert feed. It does not launch a second Wi-Fi scan that would interrupt channel hopping. `SYNC` refreshes the feed. |
| Firmware Update | SD update from `/firmware.bin` or temporary Web OTA on port 8080. |

`nx_wifitools_common.h` provides shared UI helpers for the paged lists. All network-tool headers must remain beside `Nexus-S3.ino`.

## Web OTA notes

The Web OTA server starts only when the user opens Firmware Update and selects Web OTA. It uses port **8080** so it does not collide with the existing live-stream server on port 80. Each server session generates a random Basic Auth password displayed on the device (username: `admin`). Leaving the Firmware Update screen closes the server.

HTTP is not encrypted, and the image-header check is only a basic format check, not a cryptographic signature. Use OTA only on a trusted local network and flash firmware from a trusted source.

## Build environment

- Platform IO (VS Code)
- ESP32 Arduino core 4.0.0
- ESP32-S3 Dev Module, 16 MB flash, OPI PSRAM enabled
- LovyanGFX and ArduinoJson v7 (same as the original sketch)
- Install ESPAsyncWebServer and AsyncTCP in addition to the libraries above; these are required by the integrated live-stream module.

## Hardware Pinout

> ⚠️ **Experimental Configuration**
>
> This pinout is currently intended for firmware testing purposes only.
> It is not the final hardware configuration.
> GPIO assignments may change in future updates.

### Shared SPI Bus

The ILI9341 display, XPT2046 touchscreen, and SD card share
the same SPI bus, including MOSI, MISO, and SCK.
Each device uses a separate Chip Select (CS) pin.

| SPI Signal | ESP32-S3 GPIO |
|---|---|
| MOSI | GPIO11 |
| MISO | GPIO13 |
| SCK / CLK | GPIO12 |

### Device Connections

| Component | Signal | ESP32-S3 GPIO |
|---|---|---|
| ILI9341 | CS | GPIO10 |
| ILI9341 | DC | GPIO9 |
| ILI9341 | RESET | GPIO14 |
| ILI9341 | Backlight | GPIO15 |
| XPT2046 | CS | GPIO16 |
| XPT2046 | IRQ | GPIO17 |
| SD Card | CS | GPIO5 |
| BOOT Button | BOOT | GPIO0 |

### Notes

- All three SPI devices share the same MOSI, MISO, and SCK pins.
- Each SPI device has an independent Chip Select pin.
- All SPI devices must use compatible 3.3V logic.
- Hardware compatibility has not been fully tested.
- This pinout is temporary and may change in future firmware releases.

## Validation status

The new modules have been wired into the app drawer, screen renderer, touch dispatcher, and main loop. The WPS credential-erasure call was removed, Wi-Fi scanning no longer explicitly disconnects the station, and the deauth screen reuses the PWN alert feed without starting its own scan. This bundle has **not** been compiled or hardware-tested in this environment; compile and test it in Arduino IDE before flashing.

## PlatformIO

This replaces the Arduino IDE setup described above. Open this folder in VS Code (pioarduino or PlatformIO extension).

    pio run                # build
    pio run -t upload      # flash (hold BOOT and tap RESET if the port is not found)
    pio device monitor     # serial, 115200

Sources are in `src/`; the entry file is `src/main.cpp`. Settings are in `platformio.ini`.
`fix_includes.py` is required: without it the USB library fails to find `FS.h`.
The build was checked with git checkouts of the libraries, not registry downloads. Not tested on hardware.

## Flash layout (changed)
`partitions_nexus.csv`: NEXUS lives in `factory` (4 MB), SD programs in `userapp` (11 MB).
Upload once over USB with `pio run -t upload`; settings (NVS) keep their place.
`.bin` programs: build from `app_template/`, copy `firmware.bin` to the SD card, then SD Card > tap > RUN.
