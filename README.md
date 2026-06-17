# DashCam Storage Server

ESP-IDF firmware for ESP32-S3 that turns the device into a Wi-Fi Access Point and HTTP storage server for managing MP4 videos on an SD card. Users connect to the device Wi-Fi, open the local web app, and can list videos, stream playback, upload, download, or delete files.

## Key Features

- Standalone Wi-Fi Access Point, no external router required.
- WPA2/WPA3 Transition Mode — WPA3 clients use SAE automatically; WPA2 clients remain compatible.
- HTTP server available at `http://192.168.1.1:9080`.
- Web app embedded directly in firmware.
- REST API for video and system status management.
- MP4 videos stored on the SD card at `/sdcard/videos`.
- HTTP Range / `206 Partial Content` support for browser video playback, including iOS Safari.
- Uploads are written to a temporary file and renamed only after completion to avoid broken partial files.
- MP4 duration parsing from the `moov/mvhd` boxes.
- PSRAM buffers, Wi-Fi/LWIP, and async workers tuned for large video files.

## Hardware

The firmware targets an ESP32-S3 board with PSRAM and an SD card connected through SDMMC.

| Item | Specification |
| --- | --- |
| MCU | ESP32-S3 |
| Framework | ESP-IDF |
| CPU | 240 MHz |
| Flash | 16 MB |
| PSRAM | Octal PSRAM, 80 MHz |
| SD card | SDMMC, FATFS |
| HTTP port | `9080` |

SDMMC GPIO mapping:

| Signal | GPIO |
| --- | --- |
| CLK | GPIO11 |
| D0 | GPIO12 |
| CMD | GPIO13 |
| D1 | GPIO16 |
| D2 | GPIO17 |
| D3 | GPIO18 |

## Default Wi-Fi

| Item | Value |
| --- | --- |
| SSID | `CA-DR10CBJ_512980M10` |
| Password | `512980M10_345678` |
| Device IP | `192.168.1.1` |
| Channel | `1` |
| Max clients | `4` |
| Auth | WPA2/WPA3 Transition (SAE) |

After flashing the firmware, connect to the Wi-Fi above and open:

```text
http://192.168.1.1:9080/
```

## REST API

Base URL:

```text
http://192.168.1.1:9080/api/v1
```

### System

| Method | Endpoint | Description |
| --- | --- | --- |
| `GET` | `/system/status` | Firmware version and SD card status |
| `GET` | `/system/storage` | SD card capacity and usage |

### Video

| Method | Endpoint | Description |
| --- | --- | --- |
| `GET` | `/video-files` | List MP4 videos |
| `GET` | `/video-files/{filename}` | Stream/download a video |
| `POST` | `/video-files?filename={filename}` | Upload an MP4 video |
| `DELETE` | `/video-files/{filename}` | Delete a video |

Valid filenames may contain only letters, numbers, `.`, `_`, and `-`, must be at most 127 characters long, must end with `.mp4`, and must not contain `..`.

## Project Structure

```text
.
├── main/                    # Firmware boot sequence
├── components/
│   ├── api/                 # Video and system REST APIs
│   ├── network/             # Wi-Fi AP and HTTP server
│   ├── storage/             # SD card / FATFS
│   └── ui/                  # Embedded web app
├── assets/images/           # Assets embedded into firmware
├── docs/                    # Documentation, product image, and screenshots
├── partitions.csv           # Partition table
├── version.txt              # Firmware version (read by ESP-IDF at build time)
└── sdkconfig.defaults       # ESP-IDF default configuration
```

## Build and Flash

ESP-IDF must be installed and the environment must be exported before running these commands.

Build:

```bash
idf.py build
```

Flash:

```bash
idf.py -p /dev/tty.usbmodem101 flash
```

Monitor:

```bash
idf.py -p /dev/tty.usbmodem101 monitor
```

Build, flash, and monitor:

```bash
idf.py -p /dev/tty.usbmodem101 build flash monitor
```

Change the serial port if your device is not available at `/dev/tty.usbmodem101`.

## Web App

The web app is served at `/` and calls the local APIs directly. The current UI provides:

- SD card status.
- Used/total storage progress bar.
- Total video count.
- Video upload.
- Video search and sorting.
- Browser-generated thumbnails using HTML5 video/canvas.
- Modal video playback.
- Video download and delete actions.

The detailed technical specification is available at [docs/dashcam_storage_server_spec.md](docs/dashcam_storage_server_spec.md).

## Runtime Notes

- If the SD card cannot be mounted, the firmware still starts Wi-Fi and the HTTP server, but file operations will fail.
- The firmware tries multiple SDMMC mount configurations, from 4-bit high-speed down to 1-bit default-speed.
- Uploads use a temporary `.{filename}.tmp` file and only rename it to the final file after the full payload is written.
- Video streaming uses a 64 KB buffer, while uploads use a 128 KB buffer; both prefer PSRAM allocation.
- The current API does not provide authentication or HTTPS and is intended for the device local network.

## Technical Specification

See the full specification:

[docs/dashcam_storage_server_spec.md](docs/dashcam_storage_server_spec.md)
