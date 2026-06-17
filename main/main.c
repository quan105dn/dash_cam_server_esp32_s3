#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"

// Component headers
#include "sdcard.h"
#include "wifi_ap.h"
#include "http_server.h"

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "=== DashCam Storage Server Starting (v%s) ===", esp_app_get_description()->version);
    
    // Reduce HTTP server log verbosity
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);
    
    // Initialize NVS (required for Wi-Fi)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition was truncated, erasing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_LOGI(TAG, "NVS initialized");
    
    // Initialize SD Card
    ret = sdcard_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD Card initialization failed!");
        ESP_LOGE(TAG, "System will continue but file operations will fail");
    }
    
    // Initialize Wi-Fi AP
    ret = wifi_ap_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi AP initialization failed!");
        return;
    }
    
    // Start HTTP Server
    ret = http_server_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "HTTP Server start failed!");
        return;
    }
    
    ESP_LOGI(TAG, "=== DashCam Storage Server Ready ===");
    ESP_LOGI(TAG, "API Base URL: http://192.168.1.1:9080/api/v1");
    ESP_LOGI(TAG, "Wi-Fi SSID: CA-DR10CBJ_512980M10");
    ESP_LOGI(TAG, "Wi-Fi Password: 512980M10_345678");
    
    // Print SD Card info
    if (sdcard_is_mounted()) {
        uint64_t total_bytes, used_bytes;
        if (sdcard_get_size(&total_bytes, &used_bytes) == ESP_OK) {
            ESP_LOGI(TAG, "SD Card: %.2f MB total, %.2f MB used", 
                     total_bytes / (1024.0 * 1024.0),
                     used_bytes / (1024.0 * 1024.0));
        }
    }
    
    // Main loop - monitor system status
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        
        int client_count = wifi_ap_get_client_count();
        ESP_LOGI(TAG, "Status: %d clients connected, SD: %s",
                 client_count,
                 sdcard_is_mounted() ? "mounted" : "NOT MOUNTED");
    }
}
