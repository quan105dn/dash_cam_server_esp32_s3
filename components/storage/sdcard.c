#include "sdcard.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "driver/gpio.h"
#include "sdmmc_cmd.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <sys/stat.h>

static const char *TAG = "sdcard";
static sdmmc_card_t *card = NULL;
static bool is_mounted = false;
static size_t mounted_bus_width = 0;
static uint32_t mounted_freq_khz = 0;

static esp_err_t sdcard_mount_sdmmc(size_t width, uint32_t max_freq_khz,
                                    const esp_vfs_fat_sdmmc_mount_config_t *mount_config)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = max_freq_khz;

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = width;
    slot_config.clk = SD_CLK;
    slot_config.cmd = SD_CMD;
    slot_config.d0 = SD_D0;
    slot_config.d1 = (width == 4) ? SD_D1 : GPIO_NUM_NC;
    slot_config.d2 = (width == 4) ? SD_D2 : GPIO_NUM_NC;
    slot_config.d3 = (width == 4) ? SD_D3 : GPIO_NUM_NC;
    slot_config.cd = SD_CD;
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    
    ESP_LOGI(TAG, "Mounting SD card via SDMMC %u-bit at %lu kHz...",
             width, max_freq_khz);

    return esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config,
                                   mount_config, &card);
}

esp_err_t sdcard_init(void)
{
    ESP_LOGI(TAG, "Initializing SD card (SDMMC mode)");
    
    // SD card mount configuration
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 15,  // Increased for async workers (6 workers + reserves for concurrent requests)
        .allocation_unit_size = 16 * 1024  // 16KB clusters
    };
    
    const struct {
        size_t width;
        uint32_t freq_khz;
        const char *label;
    } mount_attempts[] = {
        {4, SDMMC_FREQ_HIGHSPEED, "4-bit high-speed"},
        {4, SDMMC_FREQ_DEFAULT, "4-bit default-speed"},
        {4, 10000, "4-bit conservative"},
        {4, 5000, "4-bit low-speed"},
        {1, SDMMC_FREQ_DEFAULT, "1-bit default-speed"},
    };

    esp_err_t ret = ESP_FAIL;
    for (size_t i = 0; i < sizeof(mount_attempts) / sizeof(mount_attempts[0]); i++) {
        ret = sdcard_mount_sdmmc(mount_attempts[i].width,
                                 mount_attempts[i].freq_khz,
                                 &mount_config);
        if (ret == ESP_OK) {
            mounted_bus_width = mount_attempts[i].width;
            mounted_freq_khz = mount_attempts[i].freq_khz;
            break;
        }

        ESP_LOGW(TAG, "%s mount failed: %s (0x%x)",
                 mount_attempts[i].label, esp_err_to_name(ret), ret);
        sdmmc_host_deinit();
        card = NULL;
    }
    
    if (ret == ESP_OK) {
        is_mounted = true;
        ESP_LOGI(TAG, "✓ SD card mounted successfully via SDMMC %u-bit at %lu kHz",
                 mounted_bus_width, mounted_freq_khz);
        
        // Print card info
        ESP_LOGI(TAG, "Card Name: %s", card->cid.name);
        ESP_LOGI(TAG, "Card Type: %s", (card->ocr & (1<<30)) ? "SDHC/SDXC" : "SDSC");
        ESP_LOGI(TAG, "Card Size: %llu MB", 
                 ((uint64_t)card->csd.capacity) * card->csd.sector_size / (1024 * 1024));
        ESP_LOGI(TAG, "Card Speed: %d kHz", card->max_freq_khz);
        
        // Alternative: decode from SCR register (SD Configuration Register)
        // But ESP-IDF sdmmc_card_t doesn't expose SCR directly
        
        // Best effort: estimate from card type and speed
        const char* estimated_class = "Unknown (check physical card)";
        if (card->max_freq_khz >= 50000) {
            estimated_class = "Class 10 or higher (UHS-I capable)";
        } else if (card->max_freq_khz >= 25000) {
            estimated_class = "Class 6-10";
        } else {
            estimated_class = "Class 4 or lower";
        }
        
        ESP_LOGI(TAG, "Estimated Speed Class: %s", estimated_class);
        ESP_LOGW(TAG, "⚠ For accurate class, check physical marking on SD card!");
        ESP_LOGW(TAG, "   Look for: [C 10], [U 1], [U 3] symbols");
        
        // Create videos directory
        sdcard_create_video_dir();
        
        return ESP_OK;
    }
    
    ESP_LOGE(TAG, "Failed to mount SD card: %s (0x%x)", esp_err_to_name(ret), ret);
    return ret;
}

void sdcard_deinit(void)
{
    if (is_mounted) {
        ESP_LOGI(TAG, "Unmounting SD card");
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, card);
        is_mounted = false;
        card = NULL;
    }
}

bool sdcard_is_mounted(void)
{
    return is_mounted;
}

esp_err_t sdcard_get_size(uint64_t *total_bytes, uint64_t *used_bytes)
{
    if (!is_mounted || !card) {
        return ESP_ERR_INVALID_STATE;
    }
    
    FATFS *fs;
    DWORD fre_clust;
    
    if (f_getfree("0:", &fre_clust, &fs) != FR_OK) {
        return ESP_FAIL;
    }
    
    uint64_t total_sectors = (fs->n_fatent - 2) * fs->csize;
    uint64_t free_sectors = fre_clust * fs->csize;
    
    *total_bytes = total_sectors * fs->ssize;
    *used_bytes = (total_sectors - free_sectors) * fs->ssize;
    
    return ESP_OK;
}

esp_err_t sdcard_create_video_dir(void)
{
    struct stat st;
    if (stat(VIDEO_DIR, &st) == -1) {
        ESP_LOGI(TAG, "Creating videos directory: %s", VIDEO_DIR);
        if (mkdir(VIDEO_DIR, 0755) != 0) {
            ESP_LOGE(TAG, "Failed to create videos directory");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}
