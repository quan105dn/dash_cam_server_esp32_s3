#include "api_system.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "sdcard.h"
#include "cJSON.h"
#include "ff.h"  // FatFS API

static const char *TAG = "api_system";

// GET /api/v1/system/storage - Get SD card storage info
static esp_err_t system_storage_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/v1/system/storage");
    
    if (!sdcard_is_mounted()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card not mounted\"}");
        return ESP_OK;
    }
    
    // Get filesystem stats using FatFS API
    FATFS *fs;
    DWORD fre_clust;
    
    if (f_getfree("0:", &fre_clust, &fs) != FR_OK) {
        ESP_LOGE(TAG, "Failed to get filesystem stats");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Cannot get storage info\"}");
        return ESP_OK;
    }
    
    // Calculate storage info
    // fs->csize = sectors per cluster
    // fre_clust = free clusters
    // fs->n_fatent = total number of clusters + 2
    
    uint64_t total_clusters = fs->n_fatent - 2;
    uint64_t free_clusters = fre_clust;
    uint64_t used_clusters = total_clusters - free_clusters;
    
    // Convert to bytes: clusters * sectors_per_cluster * bytes_per_sector
    uint64_t sector_size = fs->ssize;
    uint64_t total_bytes = total_clusters * fs->csize * sector_size;
    uint64_t free_bytes = free_clusters * fs->csize * sector_size;
    uint64_t used_bytes = used_clusters * fs->csize * sector_size;
    
    // Convert to MB for readability
    uint32_t total_mb = total_bytes / (1024 * 1024);
    uint32_t used_mb = used_bytes / (1024 * 1024);
    uint32_t free_mb = free_bytes / (1024 * 1024);
    
    float usage_percent = 0.0;
    if (total_bytes > 0) {
        usage_percent = ((float)used_bytes / total_bytes) * 100.0;
    }
    
    ESP_LOGI(TAG, "Storage: %lu MB used / %lu MB total (%.1f%%)", 
        used_mb, total_mb, usage_percent);
    
    // Build JSON response
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "totalBytes", total_bytes);
    cJSON_AddNumberToObject(root, "usedBytes", used_bytes);
    cJSON_AddNumberToObject(root, "freeBytes", free_bytes);
    cJSON_AddNumberToObject(root, "totalMB", total_mb);
    cJSON_AddNumberToObject(root, "usedMB", used_mb);
    cJSON_AddNumberToObject(root, "freeMB", free_mb);
    cJSON_AddNumberToObject(root, "usagePercent", usage_percent);
    
    char *json_str = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json_str);
    
    free(json_str);
    cJSON_Delete(root);
    
    return ESP_OK;
}

// GET /api/v1/system/status - Get system status (SD card, etc)
static esp_err_t system_status_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/v1/system/status");
    
    const esp_app_desc_t *app_desc = esp_app_get_description();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "firmwareVersion", app_desc->version);
    cJSON_AddBoolToObject(root, "sdCardMounted", sdcard_is_mounted());
    
    char *json_str = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json_str);
    
    free(json_str);
    cJSON_Delete(root);
    
    return ESP_OK;
}

esp_err_t api_system_register_handlers(httpd_handle_t server)
{
    ESP_LOGI(TAG, "Registering system API handlers");
    
    // GET /api/v1/system/storage
    httpd_uri_t storage_uri = {
        .uri       = "/api/v1/system/storage",
        .method    = HTTP_GET,
        .handler   = system_storage_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &storage_uri);
    
    // GET /api/v1/system/status
    httpd_uri_t status_uri = {
        .uri       = "/api/v1/system/status",
        .method    = HTTP_GET,
        .handler   = system_status_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &status_uri);
    
    ESP_LOGI(TAG, "System API handlers registered successfully");
    return ESP_OK;
}
