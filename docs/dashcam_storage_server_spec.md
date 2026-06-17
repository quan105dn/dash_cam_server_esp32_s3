# DashCam Storage Server - Technical Specification

Document version: 1.1  
Last updated: 2026-06-17  
Firmware project: `dash-cam`  
Platform: ESP-IDF / ESP32-S3

## 1. Product Overview

DashCam Storage Server is firmware that turns an ESP32-S3 control unit into a local video storage server for a dashcam. The device starts its own Wi-Fi Access Point, mounts an SD card through SDMMC, and provides both a REST API and an embedded web app for viewing, uploading, downloading, streaming, and deleting MP4 video files.

![Product hardware overview](./product_overview.png)

Main firmware goals:

- Store MP4 videos on the SD card under `/sdcard/videos`.
- Provide a standalone Wi-Fi AP with no external router dependency.
- Serve the web interface at `http://192.168.1.1:9080/`.
- Serve the API at `http://192.168.1.1:9080/api/v1`.
- Support HTTP Range / 206 Partial Content for better browser video playback, especially on iOS Safari.
- Optimize buffers, sockets, and worker tasks for large video operations.

## 2. System Architecture

Firmware boot sequence:

1. Initialize NVS for Wi-Fi.
2. Mount the SD card through SDMMC.
3. Create `/sdcard/videos` if it does not exist.
4. Initialize the Wi-Fi AP with static IP `192.168.1.1`.
5. Start the HTTP server on port `9080`.
6. Register the video API, system API, and web UI handlers.
7. Enter the main monitoring loop, logging Wi-Fi client count and SD card status every 10 seconds.

Main components:

| Component | Role |
| --- | --- |
| `main` | Coordinates the boot sequence and runtime monitoring |
| `storage` | Mounts/unmounts the SD card, reads capacity, creates the video directory |
| `network` | Provides Wi-Fi AP and HTTP server functionality |
| `api` | Provides REST APIs for videos and system status |
| `ui` | Provides the HTML/CSS/JS web app embedded in firmware |

## 3. Hardware Specification

### 3.1 MCU and Platform

| Item | Specification |
| --- | --- |
| Target MCU | ESP32-S3 |
| Framework | ESP-IDF |
| CPU frequency | 240 MHz |
| Configured flash size | 16 MB |
| PSRAM | Enabled, Octal PSRAM, 80 MHz |
| Console UART | UART0, 115200 baud |
| Secondary console | USB Serial/JTAG enabled for boot monitoring |

### 3.2 SD Card Storage

| Item | Specification |
| --- | --- |
| Bus | SDMMC |
| Mount point | `/sdcard` |
| Video directory | `/sdcard/videos` |
| Filesystem | FATFS through `esp_vfs_fat_sdmmc_mount` |
| Allocation unit | 16 KB |
| Maximum open files | 15 |
| Long filename support | Enabled, FATFS maximum 255 characters |
| Card detect | Not used, `GPIO_NUM_NC` |

SDMMC GPIO mapping:

| Signal | GPIO |
| --- | --- |
| CLK | GPIO11 |
| D0 | GPIO12 |
| CMD | GPIO13 |
| D1 | GPIO16 |
| D2 | GPIO17 |
| D3 | GPIO18 |

SD card mount strategy:

1. SDMMC 4-bit high-speed.
2. SDMMC 4-bit default-speed.
3. SDMMC 4-bit 10 MHz.
4. SDMMC 4-bit 5 MHz.
5. SDMMC 1-bit default-speed.

The firmware automatically falls back through this sequence if mounting fails.

### 3.3 Wi-Fi

| Item | Specification |
| --- | --- |
| Mode | Access Point |
| SSID | `CA-DR10CBJ_512980M10` |
| Password | `512980M10_345678` |
| Auth | WPA2/WPA3 Transition (SAE) |
| SAE PWE method | H2E + Hunt-and-Peck (`WPA3_SAE_PWE_BOTH`) |
| PMF | Capable, not required (allows WPA2 clients) |
| Channel | 1 |
| Max clients | 4 |
| AP IP | `192.168.1.1` |
| Netmask | `255.255.255.0` |
| DHCP server | Enabled |
| Bandwidth | HT40 / 40 MHz |
| Power save | Disabled |

Wi-Fi buffers and the TCP/IP stack are configured for video uploads and streaming:

- `CONFIG_LWIP_MAX_SOCKETS=16`
- TCP send buffer default: 40 KB
- TCP receive window default: 40 KB
- TCP MSS: 1460 bytes
- TCP SACK enabled
- TCP out-of-order queue enabled
- Wi-Fi AMPDU TX/RX enabled
- Dynamic Wi-Fi TX buffers: 40
- Dynamic Wi-Fi RX buffers: 64

### 3.4 Enclosure and External Controls From Product Image

Based on `product_overview.png`, the prototype/control unit includes:

- Compact enclosure.
- `UART / COM` port.
- `USB / OTG` port.
- `USB-C Charging Port`.
- LED battery capacity indicator.
- `Power On/Off` switch.
- `Reset` button.
- `Boot` button.
- Internal battery.

Quantitative values such as battery capacity, charging current, operating voltage, enclosure dimensions, and battery cell type are not defined in the current source code.

## 4. Flash Partition Table

| Partition | Type | Subtype | Offset | Size |
| --- | --- | --- | --- | --- |
| `nvs` | data | nvs | `0x9000` | `0x6000` |
| `phy_init` | data | phy | `0xf000` | `0x1000` |
| `factory` | app | factory | `0x10000` | `0x400000` |
| `spiffs` | data | spiffs | `0x410000` | `0xBF0000` |

Note: the current firmware embeds the web UI directly as a C string and embeds the GIF icon through `EMBED_FILES`. The `spiffs` partition is allocated but no current source code path was found that serves static web assets from it.

## 5. HTTP Server

| Item | Specification |
| --- | --- |
| Port | `9080` |
| Base URL | `http://192.168.1.1:9080` |
| API base | `/api/v1` |
| Max URI handlers | 15 |
| Max response headers | 8 |
| Max open sockets | 12 |
| HTTP server stack | 24 KB |
| Core pinning | Core 1 |
| Task priority | 10 |
| Send timeout | 60 seconds |
| Receive timeout | 10 seconds |
| LRU purge | Enabled |
| URI wildcard matching | Enabled |

New sockets are tuned for streaming:

- `TCP_NODELAY` is enabled to reduce Nagle-related delay.
- `SO_KEEPALIVE` is enabled.
- Keep-alive idle: 2 seconds.
- Keep-alive interval: 1 second.
- Keep-alive count: 3.

## 6. REST API

### 6.1 System API

#### `GET /api/v1/system/status`

Returns firmware version and SD card mount status.

Example response:

```json
{
  "firmwareVersion": "1.0.0",
  "sdCardMounted": true
}
```

#### `GET /api/v1/system/storage`

Returns SD card capacity and usage information.

Example response:

```json
{
  "totalBytes": 62500000000,
  "usedBytes": 77594624,
  "freeBytes": 62422405376,
  "totalMB": 59604,
  "usedMB": 74,
  "freeMB": 59530,
  "usagePercent": 0.12
}
```

If the SD card is not mounted, the API returns `503 Service Unavailable`.

### 6.2 Video Files API

#### `GET /api/v1/video-files`

Lists `.mp4` files under `/sdcard/videos`.

Example response:

```json
{
  "numOfFiles": 4,
  "files": [
    {
      "filename": "20270406163211A_0g00.mp4",
      "locked": false,
      "fileSize": 17825792,
      "duration": 31
    }
  ]
}
```

The firmware only lists regular files with a `.mp4` extension, case-insensitive.

#### `GET /api/v1/video-files/{filename}`

Streams or downloads an MP4 file.

Supported behavior:

- HTTP `200 OK` for full file requests.
- HTTP `206 Partial Content` for `Range: bytes=start-end`, `bytes=start-`, and `bytes=-suffix`.
- HTTP `416 Range Not Satisfiable` for invalid ranges.
- `Accept-Ranges: bytes` header.
- `Content-Type: video/mp4` header.
- `Content-Disposition: inline` header.
- `Cache-Control: public, max-age=31536000, immutable` header.
- CORS header `Access-Control-Allow-Origin: *`.

Stream buffer:

- `VIDEO_STREAM_BUFFER_SIZE = 64 KB`
- Prefer PSRAM allocation.
- Retry logic is used when TCP send is blocked/EAGAIN.
- CPU is yielded every 64 KB block.

#### `POST /api/v1/video-files?filename={filename}`

Uploads an MP4 file to `/sdcard/videos`.

Behavior:

- Filename is read from the `filename` query parameter.
- Upload is first written to a temporary file named `/.{filename}.tmp`.
- The temp file is renamed to the final path only after successful `fflush`, `fsync`, and `fclose`.
- If the upload fails or receives fewer bytes than expected, the temporary file is deleted.
- Successful response: `{"success":true}`.

Upload buffer:

- `VIDEO_UPLOAD_BUFFER_SIZE = 128 KB`
- Prefer PSRAM allocation.

#### `DELETE /api/v1/video-files/{filename}`

Deletes an MP4 file under `/sdcard/videos`.

Successful response:

```json
{
  "success": true
}
```

If the file does not exist, the API returns `404 Not Found`.

### 6.3 Filename Rules

The firmware only accepts filenames that:

- Are 1 to 127 characters long.
- End with `.mp4`.
- Contain only letters, numbers, `.`, `_`, and `-`.
- Do not contain `..`.
- Do not contain slashes or other special characters.
- May be URL-decoded from path/query input.

These rules apply to stream/download, upload, and delete operations to prevent path traversal.

## 7. Workers, Concurrency, and Runtime Resources

The video API runs through async workers so video operations do not directly block the HTTP server task.

| Item | Specification |
| --- | --- |
| Async workers | 10 |
| Stack per worker | 8 KB |
| Worker priority | 5 |
| Queue size | 10 requests |
| SD access mutex | Present |
| Concurrent download counter | Present, used for logs |

Mutex design:

- Upload/delete operations hold the mutex during write/delete operations.
- List operations hold the mutex while calling `opendir`, then release it so reads can run concurrently.
- Download operations hold the mutex while opening the file, then release it so FAT filesystem reads can stream concurrently.

## 8. Embedded Web App

The web app is served at `/` and is written directly in `components/ui/ui_handlers.c`. The dashcam GIF icon is embedded from `assets/images/dash_cam_icon.gif`.

![Local web app screenshot](./screenshot_webapp_local.png)

UI features:

- Display SD card status.
- Display used/total storage progress.
- Display video count.
- Upload MP4 videos.
- Show videos as cards.
- Generate thumbnails in the browser using HTML5 video/canvas.
- Play videos in a modal.
- Download videos.
- Delete videos with confirmation.
- Search videos by filename.
- Sort by date, size, and duration.
- Refresh data.

APIs used by the web app:

- `GET /api/v1/system/status`
- `GET /api/v1/system/storage`
- `GET /api/v1/video-files`
- `POST /api/v1/video-files?filename=...`
- `GET /api/v1/video-files/{filename}`
- `DELETE /api/v1/video-files/{filename}`

## 9. Video Format and Metadata

The firmware focuses on MP4 files:

- Only files with the `.mp4` extension are managed.
- Duration is parsed directly from the MP4 container.
- The firmware scans top-level MP4 boxes to find `moov`.
- Inside `moov`, the firmware searches for `mvhd` to read `timescale` and `duration`.
- If duration cannot be parsed, the returned value is `0`, and the web UI displays `Unknown`.

Parser limits:

- Maximum 64 top-level MP4 boxes.
- Maximum 256 child boxes inside `moov`.

## 10. Important Build Configuration

Notable settings in `sdkconfig.defaults`:

- PSRAM is enabled and available to `malloc()`.
- Task stacks are not allowed in external memory.
- CPU frequency is 240 MHz.
- Flash size is 16 MB.
- Custom partition table is enabled.
- HTTP header length: 1024 bytes.
- URI length: 512 bytes.
- HTTP purge buffer: 8 KB.
- Watchdog enabled, 5-second timeout.
- FatFS long filename support enabled.
- WPA3 SAE support enabled: `CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT`, `CONFIG_ESP_WIFI_ENABLE_WPA3_SAE`, `CONFIG_ESP_WIFI_ENABLE_SAE_PK`, `CONFIG_ESP_WIFI_ENABLE_SAE_H2E`.

## 11. Logging and Operation

Main boot logs:

- `DashCam Storage Server Starting (vX.Y.Z)` — firmware version from `version.txt`
- `NVS initialized`
- SD card mount result.
- Wi-Fi AP startup result.
- HTTP server startup result.
- API base URL, SSID, and password.
- SD card capacity if mounted successfully.

Periodic logs:

- Number of connected Wi-Fi AP clients.
- SD card mounted/not mounted status.

Video logs:

- List/upload/download/delete requests.
- Range request and Content-Range details.
- Upload progress about every 5 MB.
- Stream progress about every 10 MB.
- Stream speed in KB/s.
- Number of concurrent downloads.

## 12. Current Status and Items To Confirm

Implemented in firmware:

- Standalone Wi-Fi AP with WPA2/WPA3 Transition Mode (SAE).
- Firmware version exposed via `version.txt` and `/api/v1/system/status`.
- SDMMC SD card storage.
- Full REST API for list, stream, upload, and delete.
- System API for status/storage.
- Embedded web app.
- HTTP Range streaming.
- PSRAM buffer, Wi-Fi/LWIP, and socket keep-alive tuning.

Not found in the current source code:

- Camera integration or direct camera recording.
- RTC/NTP time synchronization.
- Authentication for web/API access.
- HTTPS/TLS.
- OTA update.
- Real file-locking behavior; the API currently returns `"locked": false`.
- Quota management or automatic deletion of old videos when the SD card is full.
- Use of the SPIFFS partition for serving web assets.
- Quantitative battery/charging specifications.

## 13. Source References

- Boot sequence: `main/main.c`
- Wi-Fi AP: `components/network/wifi_ap.c`, `components/network/wifi_ap.h`
- HTTP server: `components/network/http_server.c`, `components/network/http_server.h`
- SD card: `components/storage/sdcard.c`, `components/storage/sdcard.h`
- Video API: `components/api/api_video_files.c`, `components/api/api_video_files.h`
- System API: `components/api/api_system.c`
- Web UI: `components/ui/ui_handlers.c`
- Build configuration: `sdkconfig.defaults`
- Firmware version: `version.txt`
- Partition table: `partitions.csv`
- Product image: `docs/product_overview.png`
- Web app screenshot: `docs/screenshot_webapp_local.png`
