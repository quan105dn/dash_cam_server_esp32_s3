#ifndef SDCARD_H
#define SDCARD_H

#include "esp_err.h"
#include <stdbool.h>

// SD Card mount point
#define SD_MOUNT_POINT "/sdcard"
#define VIDEO_DIR "/sdcard/videos"

// SD Card SDMMC 4-bit Pin Configuration (ESP32-S3 GPIO matrix)
#define SD_CLK   11
#define SD_D0    12
#define SD_CMD   13
#define SD_D1    16
#define SD_D2    17
#define SD_D3    18

// Card detect is optional. Use GPIO_NUM_NC when not connected.
#define SD_CD    GPIO_NUM_NC

// ============================================================
// PSRAM-optimized buffer sizes for video operations
// ============================================================
// Upload buffer: 128KB (PSRAM) - reduces SD write cycles
#define VIDEO_UPLOAD_BUFFER_SIZE    (128 * 1024)

// Stream/Download buffer: 64KB (PSRAM) - optimized for higher throughput (iOS Safari + PC)
#define VIDEO_STREAM_BUFFER_SIZE    (64 * 1024)

// File list cache: up to 500 files metadata in PSRAM
#define VIDEO_FILE_CACHE_MAX        500

/**
 * @brief Initialize and mount SD card via SDMMC 4-bit bus
 * @return ESP_OK on success
 */
esp_err_t sdcard_init(void);

/**
 * @brief Unmount and deinitialize SD card
 */
void sdcard_deinit(void);

/**
 * @brief Check if SD card is mounted
 * @return true if mounted
 */
bool sdcard_is_mounted(void);

/**
 * @brief Get SD card size info
 * @param total_bytes Total capacity in bytes
 * @param used_bytes Used space in bytes
 * @return ESP_OK on success
 */
esp_err_t sdcard_get_size(uint64_t *total_bytes, uint64_t *used_bytes);

/**
 * @brief Create videos directory if not exists
 * @return ESP_OK on success
 */
esp_err_t sdcard_create_video_dir(void);

#endif // SDCARD_H
