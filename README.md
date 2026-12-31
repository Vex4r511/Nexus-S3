# NEXUS-S3

Touchscreen firmware for ESP32-S3 N16R8 with an ILI9341 TFT and XPT2046 touch controller. Built around Arduino and PlatformIO.

> This repository is based on the supplied v13 source bundle. The packaging and documentation have not been verified by compiling or testing on hardware.

## Features

- Touchscreen application launcher
- Wi-Fi and BLE scanning and monitoring
- Local network host discovery
- SD card application launcher and firmware updates
- Device settings and diagnostics

## Hardware

| Component | Target |
| --- | --- |
| MCU | ESP32-S3 |
| Flash | 16 MB |
| PSRAM | 8 MB OPI |
| Display | ILI9341, 2.8 inch |
| Touch | XPT2046 |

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

## Build

Install PlatformIO in VS Code, open the repository root, then run:

```sh
pio run
```

Upload and monitor:

```sh
pio run -t upload
pio device monitor
```

Default environment: `nexus-s3`. See `platformio.ini` for dependencies, USB settings and partition layout.

## Repository layout

```text
src/                    Firmware sources
app_template/           Template for SD applications
docs/                   Documentation and original bundle notes
platformio.ini          Build configuration
partitions_nexus.csv    Flash partition layout
fix_includes.py         Build pre-script
boot_nexus.py           Build post-script
```

## SD applications

The supplied project notes describe a separate `userapp` partition and an application template under `app_template/`. Review its configuration before building or installing external firmware.

## Security

Network monitoring should be limited to systems you own or are authorized to administer. Use trusted firmware images and trusted local networks for updates. The original notes warn that web OTA uses unencrypted HTTP and does not verify cryptographic signatures.

## Validation and limitations

- Original project notes are preserved in `docs/ORIGINAL_NOTES.md`.
- Pin assignments and display configuration should be checked against your board before flashing.
- No hardware compatibility or successful build is claimed by this repository packaging.
- No license is included in the supplied bundle. Permission to redistribute third-party or original project code has not been established.

## Contributing

Open an issue with the board revision, build log and reproduction steps. For pull requests, keep hardware-specific changes isolated and document how they were tested.
