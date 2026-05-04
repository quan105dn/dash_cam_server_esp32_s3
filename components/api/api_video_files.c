#include "api_video_files.h"
#include "esp_log.h"
#include "sdcard.h"
#include "esp_heap_caps.h"
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <ctype.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

static const char *TAG = "api_video";

// Mutex for SD card access
static SemaphoreHandle_t sd_mutex = NULL;

// Concurrent requests tracking for analysis
static volatile uint32_t concurrent_downloads = 0;

#define VIDEO_FILENAME_MAX_LEN 127
#define MP4_MAX_TOP_LEVEL_BOXES 64
#define MP4_MAX_MOOV_CHILD_BOXES 256

// ============== Async Worker Tasks ==============
#define MAX_ASYNC_WORKERS 10  // Concurrent worker tasks (iOS Safari needs 7+: 1 list + 3 probe + 3-5 streams)
#define ASYNC_WORKER_STACK_SIZE 8192  // 8KB stack per worker (need space for 32KB PSRAM buffer)
#define ASYNC_WORKER_PRIORITY 5  // Medium priority

// Handler function type
typedef esp_err_t (*async_handler_fn_t)(httpd_req_t *req);

// Async request structure
typedef struct {
    httpd_req_t *req;
    async_handler_fn_t handler;
} async_request_t;

// Worker infrastructure
static QueueHandle_t async_request_queue = NULL;
static SemaphoreHandle_t worker_ready_count = NULL;
static TaskHandle_t worker_handles[MAX_ASYNC_WORKERS];

static bool parse_size_t_value(const char *str, size_t *value)
{
    if (!str || *str == '\0' || !value) {
        return false;
    }

    errno = 0;
    char *end = NULL;
    unsigned long long parsed = strtoull(str, &end, 10);
    if (errno == ERANGE || end == str || *end != '\0' || parsed > SIZE_MAX) {
        return false;
    }

    *value = (size_t)parsed;
    return true;
}

static int hex_to_int(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool url_decode_component(const char *input, char *output, size_t output_size)
{
    if (!input || !output || output_size == 0) {
        return false;
    }

    size_t out_len = 0;
    for (size_t i = 0; input[i] != '\0'; i++) {
        unsigned char decoded = (unsigned char)input[i];

        if (input[i] == '%') {
            int hi = hex_to_int(input[i + 1]);
            int lo = hex_to_int(input[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            decoded = (unsigned char)((hi << 4) | lo);
            i += 2;
        }

        if (decoded == '\0' || out_len + 1 >= output_size) {
            return false;
        }
        output[out_len++] = (char)decoded;
    }

    output[out_len] = '\0';
    return true;
}

static bool has_mp4_extension(const char *filename)
{
    size_t len = strlen(filename);
    return len > 4 && strcasecmp(filename + len - 4, ".mp4") == 0;
}

static bool is_valid_video_filename(const char *filename)
{
    if (!filename) {
        return false;
    }

    size_t len = strlen(filename);
    if (len == 0 || len > VIDEO_FILENAME_MAX_LEN || !has_mp4_extension(filename)) {
        return false;
    }

    if (strcmp(filename, ".") == 0 || strcmp(filename, "..") == 0 || strstr(filename, "..")) {
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)filename[i];
        if (isalnum(c) || c == '.' || c == '_' || c == '-') {
            continue;
        }
        return false;
    }

    return true;
}

static bool extract_valid_filename_from_uri(const char *uri, char *filename, size_t filename_size)
{
    if (!uri || !filename || filename_size == 0) {
        return false;
    }

    const char *filename_start = strrchr(uri, '/');
    if (!filename_start || filename_start[1] == '\0') {
        return false;
    }

    filename_start++;
    size_t raw_len = strcspn(filename_start, "?#");
    if (raw_len == 0 || raw_len >= 160) {
        return false;
    }

    char raw_filename[160] = {0};
    memcpy(raw_filename, filename_start, raw_len);

    if (!url_decode_component(raw_filename, filename, filename_size)) {
        return false;
    }

    return is_valid_video_filename(filename);
}

static uint32_t read_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) |
           ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) |
           (uint32_t)data[3];
}

static uint64_t read_be64(const uint8_t *data)
{
    return ((uint64_t)read_be32(data) << 32) | (uint64_t)read_be32(data + 4);
}

static bool read_mp4_box_header(FILE *file, uint64_t file_size, uint64_t box_start,
                                uint64_t *box_size, uint64_t *header_size, char type[5])
{
    if (!file || !box_size || !header_size || !type || box_start + 8 > file_size ||
        box_start > LONG_MAX) {
        return false;
    }

    if (fseek(file, (long)box_start, SEEK_SET) != 0) {
        return false;
    }

    uint8_t header[16] = {0};
    if (fread(header, 1, 8, file) != 8) {
        return false;
    }

    uint32_t size32 = read_be32(header);
    memcpy(type, header + 4, 4);
    type[4] = '\0';

    *header_size = 8;
    if (size32 == 1) {
        if (box_start + 16 > file_size || fread(header + 8, 1, 8, file) != 8) {
            return false;
        }
        *box_size = read_be64(header + 8);
        *header_size = 16;
    } else if (size32 == 0) {
        *box_size = file_size - box_start;
    } else {
        *box_size = size32;
    }

    if (*box_size < *header_size || box_start + *box_size > file_size) {
        return false;
    }

    return true;
}

static uint32_t parse_mvhd_duration(FILE *file, uint64_t payload_start, uint64_t payload_size)
{
    if (!file || payload_start > LONG_MAX || payload_size < 20) {
        return 0;
    }

    if (fseek(file, (long)payload_start, SEEK_SET) != 0) {
        return 0;
    }

    uint8_t version_flags[4] = {0};
    if (fread(version_flags, 1, sizeof(version_flags), file) != sizeof(version_flags)) {
        return 0;
    }

    uint8_t version = version_flags[0];
    uint32_t timescale = 0;
    uint64_t duration = 0;

    if (version == 0) {
        uint8_t data[16] = {0};
        if (payload_size < 20 || fread(data, 1, sizeof(data), file) != sizeof(data)) {
            return 0;
        }
        timescale = read_be32(data + 8);
        duration = read_be32(data + 12);
    } else if (version == 1) {
        uint8_t data[28] = {0};
        if (payload_size < 32 || fread(data, 1, sizeof(data), file) != sizeof(data)) {
            return 0;
        }
        timescale = read_be32(data + 16);
        duration = read_be64(data + 20);
    } else {
        return 0;
    }

    if (timescale == 0 || duration == 0) {
        return 0;
    }

    uint64_t seconds = (duration + (timescale / 2)) / timescale;
    return seconds > UINT32_MAX ? UINT32_MAX : (uint32_t)seconds;
}

static uint32_t parse_moov_duration(FILE *file, uint64_t file_size,
                                    uint64_t moov_payload_start, uint64_t moov_payload_size)
{
    uint64_t pos = moov_payload_start;
    uint64_t moov_end = moov_payload_start + moov_payload_size;

    for (int i = 0; i < MP4_MAX_MOOV_CHILD_BOXES && pos + 8 <= moov_end; i++) {
        uint64_t child_size = 0;
        uint64_t child_header_size = 0;
        char child_type[5] = {0};

        if (!read_mp4_box_header(file, file_size, pos, &child_size, &child_header_size, child_type)) {
            break;
        }

        if (pos + child_size > moov_end) {
            break;
        }

        if (strcmp(child_type, "mvhd") == 0) {
            return parse_mvhd_duration(file, pos + child_header_size, child_size - child_header_size);
        }

        pos += child_size;
    }

    return 0;
}

static uint32_t get_mp4_duration(const char *filepath, uint64_t file_size)
{
    if (!filepath || file_size < 8) {
        return 0;
    }

    FILE *file = fopen(filepath, "rb");
    if (!file) {
        ESP_LOGW(TAG, "Cannot open MP4 for duration: %s", filepath);
        return 0;
    }

    uint32_t duration = 0;
    uint64_t pos = 0;

    for (int i = 0; i < MP4_MAX_TOP_LEVEL_BOXES && pos + 8 <= file_size; i++) {
        uint64_t box_size = 0;
        uint64_t header_size = 0;
        char type[5] = {0};

        if (!read_mp4_box_header(file, file_size, pos, &box_size, &header_size, type)) {
            ESP_LOGD(TAG, "Stop MP4 duration scan at offset %llu for %s",
                     (unsigned long long)pos, filepath);
            break;
        }

        if (strcmp(type, "moov") == 0) {
            duration = parse_moov_duration(file, file_size, pos + header_size, box_size - header_size);
            break;
        }

        pos += box_size;
    }

    fclose(file);
    return duration;
}

// ============== Async Worker Functions ==============

// Queue an async request for worker processing
static esp_err_t queue_async_request(httpd_req_t *req, async_handler_fn_t handler) {
    if (!async_request_queue || !worker_ready_count) {
        ESP_LOGE(TAG, "Async workers not initialized");
        return ESP_FAIL;
    }
    
    // Clone the request for async processing
    httpd_req_t *async_req = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async_req);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create async request copy: %s", esp_err_to_name(err));
        return err;
    }
    
    // Check if any worker is available (non-blocking check with 0 timeout)
    if (xSemaphoreTake(worker_ready_count, 0) == pdFALSE) {
        ESP_LOGW(TAG, "All workers busy, rejecting request");
        httpd_req_async_handler_complete(async_req);
        return ESP_ERR_TIMEOUT;
    }
    
    // Queue the async request
    async_request_t async_work = {
        .req = async_req,
        .handler = handler
    };
    
    if (xQueueSend(async_request_queue, &async_work, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to queue async request");
        xSemaphoreGive(worker_ready_count);  // Return semaphore
        httpd_req_async_handler_complete(async_req);
        return ESP_FAIL;
    }
    
    ESP_LOGI(TAG, "Queued async request for worker processing");
    return ESP_OK;
}

// Worker task loop
static void async_worker_task(void *arg) {
    int worker_id = (int)arg;
    ESP_LOGI(TAG, "Async worker %d started", worker_id);
    
    while (true) {
        // Signal that this worker is ready
        xSemaphoreGive(worker_ready_count);
        
        // Wait for async request
        async_request_t async_work;
        if (xQueueReceive(async_request_queue, &async_work, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "Worker %d processing: %s", worker_id, async_work.req->uri);
            
            // Execute handler (may return error if client disconnected)
            esp_err_t ret = async_work.handler(async_work.req);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Worker %d handler failed: %s", worker_id, esp_err_to_name(ret));
            }
            
            // CRITICAL: Always complete async request to cleanup cloned request
            // This releases the socket fd and prevents "session already exists" errors
            esp_err_t complete_ret = httpd_req_async_handler_complete(async_work.req);
            if (complete_ret != ESP_OK) {
                ESP_LOGE(TAG, "Worker %d failed to complete async request: %s (socket may be orphaned)",
                         worker_id, esp_err_to_name(complete_ret));
            }
            
            ESP_LOGI(TAG, "Worker %d completed request", worker_id);
        }
    }
}

// Start async worker tasks
static esp_err_t start_async_workers(void) {
    ESP_LOGI(TAG, "Starting %d async workers...", MAX_ASYNC_WORKERS);
    
    // Create counting semaphore to track available workers
    worker_ready_count = xSemaphoreCreateCounting(MAX_ASYNC_WORKERS, 0);
    if (worker_ready_count == NULL) {
        ESP_LOGE(TAG, "Failed to create worker_ready_count semaphore");
        return ESP_FAIL;
    }
    
    // Create request queue (size = 1, workers will process one at a time per worker)
    async_request_queue = xQueueCreate(MAX_ASYNC_WORKERS, sizeof(async_request_t));
    if (async_request_queue == NULL) {
        ESP_LOGE(TAG, "Failed to create async_request_queue");
        vSemaphoreDelete(worker_ready_count);
        worker_ready_count = NULL;
        return ESP_FAIL;
    }
    
    // Spawn worker tasks
    for (int i = 0; i < MAX_ASYNC_WORKERS; i++) {
        BaseType_t ret = xTaskCreate(
            async_worker_task,
            "async_worker",
            ASYNC_WORKER_STACK_SIZE,
            (void *)i,  // Pass worker ID
            ASYNC_WORKER_PRIORITY,
            &worker_handles[i]
        );
        
        if (ret != pdPASS) {
            ESP_LOGE(TAG, "Failed to create worker task %d", i);
            // Cleanup on failure
            vQueueDelete(async_request_queue);
            vSemaphoreDelete(worker_ready_count);
            async_request_queue = NULL;
            worker_ready_count = NULL;
            return ESP_FAIL;
        }
    }
    
    ESP_LOGI(TAG, "All %d async workers started successfully", MAX_ASYNC_WORKERS);
    return ESP_OK;
}



// ============== Actual Handler Implementations (called by workers) ==============

// Actual list handler (runs in worker task)
static esp_err_t video_files_list_handler_impl(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/v1/video-files (worker)");
    
    if (xSemaphoreTake(sd_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card busy\"}");
        return ESP_OK;
    }
    
    if (!sdcard_is_mounted()) {
        xSemaphoreGive(sd_mutex);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card not mounted\"}");
        return ESP_OK;
    }
    
    // Open videos directory
    DIR *dir = opendir(VIDEO_DIR);
    if (!dir) {
        xSemaphoreGive(sd_mutex);
        ESP_LOGE(TAG, "Cannot open videos directory: %s", VIDEO_DIR);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Cannot open videos directory\"}");
        return ESP_OK;
    }
    
    // CRITICAL: Release mutex immediately after opendir()
    // FAT filesystem supports concurrent reads - no need to hold mutex during iteration
    xSemaphoreGive(sd_mutex);
    ESP_LOGI(TAG, "Directory opened, released mutex for concurrent access");
    
    // Build JSON response
    cJSON *root = cJSON_CreateObject();
    cJSON *files_array = cJSON_CreateArray();
    
    struct dirent *entry;
    int file_count = 0;
    int total_entries = 0;
    
    while ((entry = readdir(dir)) != NULL) {
        total_entries++;
        ESP_LOGI(TAG, "Entry %d: '%s'", total_entries, entry->d_name);
        // Skip . and ..
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        ESP_LOGD(TAG, "Found entry: %s (type=%d)", entry->d_name, entry->d_type);
        
        // Check if file has .mp4 extension (case-insensitive)
        char *ext = strrchr(entry->d_name, '.');
        if (!ext || strcasecmp(ext, ".mp4") != 0) {
            ESP_LOGD(TAG, "Skipping non-mp4: %s (ext=%s)", entry->d_name, ext ? ext : "none");
            continue;
        }
        
        // Get file stats
        char filepath[300];
        snprintf(filepath, sizeof(filepath), "%s/%s", VIDEO_DIR, entry->d_name);
                
        struct stat st;
        if (stat(filepath, &st) == 0) {
            // Check if it's a regular file
            if (!S_ISREG(st.st_mode)) {
                ESP_LOGD(TAG, "Skipping non-regular file: %s", entry->d_name);
                continue;
            }
            
            ESP_LOGI(TAG, "Adding video: %s (size=%ld)", entry->d_name, st.st_size);
            
            cJSON *file_obj = cJSON_CreateObject();
            cJSON_AddStringToObject(file_obj, "filename", entry->d_name);
            cJSON_AddBoolToObject(file_obj, "locked", false);
            cJSON_AddNumberToObject(file_obj, "fileSize", st.st_size);
            cJSON_AddNumberToObject(file_obj, "duration",
                                    get_mp4_duration(filepath, (uint64_t)st.st_size));
            
            cJSON_AddItemToArray(files_array, file_obj);
            file_count++;
        } else {
            ESP_LOGW(TAG, "Cannot stat file: %s", entry->d_name);
        }
    }
    
    closedir(dir);
    // NOTE: Mutex already released after opendir() - no need to release here
    
    ESP_LOGI(TAG, "Total entries: %d, Video files: %d", total_entries, file_count);
    
    cJSON_AddNumberToObject(root, "numOfFiles", file_count);
    cJSON_AddItemToObject(root, "files", files_array);
    
    char *json_str = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json_str);
    
    free(json_str);
    cJSON_Delete(root);
    
    ESP_LOGI(TAG, "Listed %d video files", file_count);
    return ESP_OK;
}

// Public handler - queues request for async processing
static esp_err_t video_files_list_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/v1/video-files - queuing for worker");
    
    esp_err_t err = queue_async_request(req, video_files_list_handler_impl);
    if (err == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"All workers busy, try again\"}");
        return ESP_OK;
    } else if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Failed to queue request\"}");
        return ESP_OK;
    }
    
    return ESP_OK;
}

// Actual download handler (runs in worker task)
static esp_err_t video_file_download_handler_impl(httpd_req_t *req)
{
    // Increment concurrent counter for analysis
    uint32_t current_concurrent = __atomic_add_fetch(&concurrent_downloads, 1, __ATOMIC_SEQ_CST);
    uint32_t request_start_time = esp_log_timestamp();
    FILE *file = NULL;
    char *chunk = NULL;
    bool sd_mutex_held = false;
    bool stream_metrics_valid = false;
    size_t start_byte = 0;
    size_t end_byte = 0;
    size_t bytes_to_send = 0;
    size_t total_sent = 0;
    uint32_t start_time = request_start_time;
    
    char filename[128];
    
    if (!extract_valid_filename_from_uri(req->uri, filename, sizeof(filename))) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"error\":\"Invalid filename\"}");
        goto cleanup;
    }
    
    // Get User-Agent for client identification
    char user_agent[128] = "Unknown";
    size_t ua_len = httpd_req_get_hdr_value_len(req, "User-Agent");
    if (ua_len > 0 && ua_len < sizeof(user_agent)) {
        httpd_req_get_hdr_value_str(req, "User-Agent", user_agent, sizeof(user_agent));
    }
    
    ESP_LOGI(TAG, "▶ START [#%lu] %s | Concurrent: %lu | Client: %.50s...", 
             request_start_time, filename, current_concurrent, user_agent);
    
    // Build full path
    char filepath[300];
    snprintf(filepath, sizeof(filepath), "%s/%s", VIDEO_DIR, filename);
    
    if (xSemaphoreTake(sd_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card busy\"}");
        goto cleanup;
    }
    sd_mutex_held = true;
    
    // Open file
    file = fopen(filepath, "rb");
    if (!file) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_sendstr(req, "{\"error\":\"File not found\"}");
        goto cleanup;
    }
    
    // Get file size
    if (fseek(file, 0, SEEK_END) != 0) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Seek failed\"}");
        goto cleanup;
    }

    long file_size = ftell(file);
    if (file_size <= 0) {
        ESP_LOGW(TAG, "Rejected empty or invalid video file: %s (size=%ld)", filename, file_size);
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_sendstr(req, "{\"error\":\"File is empty or invalid\"}");
        goto cleanup;
    }

    if (fseek(file, 0, SEEK_SET) != 0) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Seek failed\"}");
        goto cleanup;
    }
    
    // IMPORTANT: Release mutex after file open
    // SD card supports concurrent reads from same FAT filesystem
    xSemaphoreGive(sd_mutex);
    sd_mutex_held = false;
    ESP_LOGI(TAG, "File opened, released mutex for concurrent access");
    
    // Parse Range header for HTTP 206 support
    start_byte = 0;
    end_byte = file_size - 1;
    bool is_range_request = false;
    bool invalid_range_request = false;
    
    size_t hdr_len = httpd_req_get_hdr_value_len(req, "Range");
    if (hdr_len > 0) {
        char *range_hdr = malloc(hdr_len + 1);
        if (!range_hdr) {
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "{\"error\":\"Memory allocation failed\"}");
            goto cleanup;
        }

        if (httpd_req_get_hdr_value_str(req, "Range", range_hdr, hdr_len + 1) == ESP_OK) {
            // Parse "bytes=start-end", "bytes=start-", or "bytes=-suffix"
            if (strncmp(range_hdr, "bytes=", 6) == 0) {
                char *range_str = range_hdr + 6;
                char *dash = strchr(range_str, '-');
                if (dash) {
                    *dash = '\0';
                    const char *end_str = dash + 1;
                    
                    // Check for suffix-byte-range-spec: "bytes=-X" (last X bytes)
                    if (strlen(range_str) == 0 && *end_str != '\0') {
                        // Suffix-byte-range: get last N bytes
                        size_t suffix_length = 0;
                        if (parse_size_t_value(end_str, &suffix_length) && suffix_length > 0) {
                            if (suffix_length >= file_size) {
                                // Suffix larger than file -> return entire file
                                start_byte = 0;
                                end_byte = file_size - 1;
                            } else {
                                // Return last suffix_length bytes
                                start_byte = file_size - suffix_length;
                                end_byte = file_size - 1;
                            }
                            is_range_request = true;
                            ESP_LOGI(TAG, "✓ Suffix-range request: last %zu bytes -> bytes=%zu-%zu/%ld", 
                                     suffix_length, start_byte, end_byte, file_size);
                        } else {
                            invalid_range_request = true;
                        }
                    }
                    // Parse normal byte-range: "bytes=start-end" or "bytes=start-"
                    else if (strlen(range_str) > 0) {
                        size_t requested_start = 0;
                        size_t requested_end = file_size - 1;
                        bool parsed_ok = parse_size_t_value(range_str, &requested_start);

                        // Parse end byte (optional)
                        if (parsed_ok && *end_str != '\0') {
                            parsed_ok = parse_size_t_value(end_str, &requested_end);
                        }

                        // Validate range (end_byte MUST be <= file_size - 1)
                        if (parsed_ok && requested_start < file_size &&
                            requested_end < file_size && requested_start <= requested_end) {
                            start_byte = requested_start;
                            end_byte = requested_end;
                            is_range_request = true;
                            size_t range_size = end_byte - start_byte + 1;
                            float range_pct = (float)range_size / file_size * 100.0f;
                            ESP_LOGI(TAG, "  ✓ Range: bytes=%zu-%zu/%ld (%.1f%%, %zu KB)", 
                                     start_byte, end_byte, file_size, range_pct, range_size / 1024);
                        } else {
                            invalid_range_request = true;
                            ESP_LOGW(TAG, "✗ Invalid range: '%s-%s' (file_size=%ld)", range_str, end_str, file_size);
                        }
                    } else {
                        invalid_range_request = true;
                    }
                } else {
                    invalid_range_request = true;
                }
            } else {
                invalid_range_request = true;
            }
        } else {
            invalid_range_request = true;
        }
        free(range_hdr);
    }

    if (invalid_range_request) {
        char content_range[64];
        snprintf(content_range, sizeof(content_range), "bytes */%ld", file_size);
        httpd_resp_set_status(req, "416 Range Not Satisfiable");
        httpd_resp_set_hdr(req, "Content-Range", content_range);
        httpd_resp_sendstr(req, "{\"error\":\"Range not satisfiable\"}");
        goto cleanup;
    }
    
    // Log if no range header (full file request)
    if (!is_range_request) {
        ESP_LOGI(TAG, "Full file request (no Range header): %ld bytes", file_size);
    }
    
    // Seek to start position
    if (fseek(file, start_byte, SEEK_SET) != 0) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Seek failed\"}");
        goto cleanup;
    }
    
    bytes_to_send = end_byte - start_byte + 1;
    
    // Send appropriate headers based on range request
    if (is_range_request) {
        httpd_resp_set_status(req, "206 Partial Content");
        char range_resp[64];
        snprintf(range_resp, sizeof(range_resp), "bytes %zu-%zu/%ld", start_byte, end_byte, file_size);
        httpd_resp_set_hdr(req, "Content-Range", range_resp);
        ESP_LOGI(TAG, "→ HTTP 206 Partial Content | Content-Range: %s", range_resp);
    } else {
        httpd_resp_set_status(req, "200 OK");
        ESP_LOGI(TAG, "→ HTTP 200 OK | Full content: %ld bytes", file_size);
    }
    
    httpd_resp_set_type(req, "video/mp4");
    
    char size_str[32];
    snprintf(size_str, sizeof(size_str), "%zu", bytes_to_send);
    httpd_resp_set_hdr(req, "Content-Length", size_str);
    httpd_resp_set_hdr(req, "Accept-Ranges", "bytes");
    
    // Set Content-Disposition for inline streaming (NOT download)
    // This allows video player to stream directly without forcing download
    char disposition[256];
    snprintf(disposition, sizeof(disposition), "inline; filename=\"%s\"", filename);
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    
    // iOS Safari optimization: Connection keep-alive to avoid TCP handshake overhead
    httpd_resp_set_hdr(req, "Connection", "keep-alive");
    
    // iOS Safari optimization: immutable cache to reduce re-requests
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=31536000, immutable");
    
    // CORS for web app access
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    
    // Log heap status before allocation
    size_t free_psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    
    // Allocate large stream buffer from PSRAM (64KB - optimized) for smooth playback
    chunk = malloc(VIDEO_STREAM_BUFFER_SIZE);
    if (!chunk) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Memory allocation failed\"}");
        goto cleanup;
    }
    
    // Verify buffer is from PSRAM
    size_t free_psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Stream buffer: %d KB from %s (PSRAM free: %zu → %zu KB)",
             VIDEO_STREAM_BUFFER_SIZE / 1024,
             (free_psram_after < free_psram_before) ? "PSRAM" : "Internal RAM",
             free_psram_before / 1024, free_psram_after / 1024);
    
    size_t bytes_read;
    start_time = esp_log_timestamp();
    stream_metrics_valid = true;
    
    // Streaming loop with TCP buffer handling
    while (total_sent < bytes_to_send) {
        // Calculate how much to read
        size_t to_read = (bytes_to_send - total_sent > VIDEO_STREAM_BUFFER_SIZE) ? 
                          VIDEO_STREAM_BUFFER_SIZE : (bytes_to_send - total_sent);
        bytes_read = fread(chunk, 1, to_read, file);
        
        if (bytes_read == 0) break;
        
        // Check if client is still connected (socket fd validity)
        int sock = httpd_req_to_sockfd(req);
        if (sock < 0) {
            ESP_LOGW(TAG, "✗ Client disconnected (invalid sockfd) at %zu/%zu bytes", total_sent, bytes_to_send);
            break;
        }
        
        // Send with retry on EAGAIN (TCP buffer full)
        esp_err_t err;
        int retry = 0;
        const int max_retry = 10;  // More retries for mobile
        
        while (retry < max_retry) {
            err = httpd_resp_send_chunk(req, chunk, bytes_read);
            
            if (err == ESP_OK) {
                break; // Success
            } else if (err == ESP_ERR_HTTPD_RESP_SEND) {
                // TCP buffer full (EAGAIN) or client disconnect, wait and retry
                retry++;
                ESP_LOGD(TAG, "TCP send blocked (EAGAIN), retry %d/%d", retry, max_retry);
                vTaskDelay(pdMS_TO_TICKS(50)); // Wait 50ms for client to drain buffer
            } else {
                // Other error (likely client disconnected)
                ESP_LOGW(TAG, "✗ Send failed at %zu/%zu bytes (err: 0x%x, %s) - client likely disconnected",
                         total_sent, bytes_to_send, err, esp_err_to_name(err));
                break;
            }
        }
        
        if (err != ESP_OK) break;
        
        total_sent += bytes_read;
        
        // Log progress every 10MB (reduce overhead with large buffer)
        if (total_sent % (10 * 1024 * 1024) < VIDEO_STREAM_BUFFER_SIZE || total_sent == bytes_to_send) {
            uint32_t elapsed = (esp_log_timestamp() - start_time) / 1000;
            float speed = (total_sent / 1024.0) / (elapsed > 0 ? elapsed : 1);
            ESP_LOGI(TAG, "Progress: %.1f MB / %.1f MB (%.1f KB/s)", 
                total_sent / 1024.0 / 1024.0, 
                bytes_to_send / 1024.0 / 1024.0, 
                speed);
        }
        
        // Yield CPU every 64KB (matches buffer size)
        if (total_sent % VIDEO_STREAM_BUFFER_SIZE == 0) {
            vTaskDelay(1);
        }
    }
    
    httpd_resp_send_chunk(req, NULL, 0); // End response
    
cleanup:
    if (chunk) {
        free(chunk);
    }
    if (file) {
        fclose(file);
    }
    if (sd_mutex_held) {
        xSemaphoreGive(sd_mutex);
    }

    uint32_t final_concurrent = __atomic_sub_fetch(&concurrent_downloads, 1, __ATOMIC_SEQ_CST);

    if (stream_metrics_valid) {
        uint32_t request_end_time = esp_log_timestamp();
        uint32_t total_duration = request_end_time - request_start_time;
        uint32_t elapsed = (esp_log_timestamp() - start_time) / 1000;
        float speed = (total_sent / 1024.0) / (elapsed > 0 ? elapsed : 1);

        if (total_sent == bytes_to_send) {
            ESP_LOGI(TAG, "◀ END [#%lu] %s | Duration: %lu ms | Speed: %.1f KB/s | Concurrent: %lu",
                     request_start_time, filename, total_duration, speed, final_concurrent);
            ESP_LOGI(TAG, "  ✓ Sent: %zu/%zu bytes [%zu-%zu] in %.1f sec",
                     total_sent, bytes_to_send, start_byte, start_byte + total_sent - 1, (float)elapsed);
        } else {
            ESP_LOGW(TAG, "◀ END [#%lu] %s | INCOMPLETE | Duration: %lu ms | Concurrent: %lu",
                     request_start_time, filename, total_duration, final_concurrent);
            ESP_LOGW(TAG, "  ✗ Sent: %zu/%zu bytes (%.1f%%), client disconnected",
                     total_sent, bytes_to_send, (float)total_sent / bytes_to_send * 100.0f);
        }
    }
    
    return ESP_OK;
}

// Public handler - queues download for async processing
static esp_err_t video_file_download_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/v1/video-files/* - queuing for worker");
    
    esp_err_t err = queue_async_request(req, video_file_download_handler_impl);
    if (err == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"All workers busy, try again\"}");
        return ESP_OK;
    } else if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Failed to queue request\"}");
        return ESP_OK;
    }
    
    return ESP_OK;
}

// Actual upload handler (runs in worker task)
static esp_err_t video_file_upload_handler_impl(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/v1/video-files (content length: %d)", req->content_len);
    
    // Get filename from query parameter
    char query[160] = {0};
    char raw_filename[160] = {0};
    char filename[128] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "filename", raw_filename, sizeof(raw_filename)) == ESP_OK) {
            if (!url_decode_component(raw_filename, filename, sizeof(filename))) {
                httpd_resp_set_status(req, "400 Bad Request");
                httpd_resp_sendstr(req, "{\"error\":\"Invalid filename encoding\"}");
                return ESP_OK;
            }
        }
    }
    
    if (strlen(filename) == 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"error\":\"Missing filename parameter\"}");
        return ESP_OK;
    }

    if (!is_valid_video_filename(filename)) {
        ESP_LOGW(TAG, "Rejected invalid upload filename: %s", filename);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"error\":\"Invalid filename\"}");
        return ESP_OK;
    }
    
    if (xSemaphoreTake(sd_mutex, pdMS_TO_TICKS(10000)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card busy\"}");
        return ESP_OK;
    }
    
    // Build file paths. Uploads go to a temp file first so partial files are never listed as videos.
    char filepath[300];
    char tmp_filepath[320];
    snprintf(filepath, sizeof(filepath), "%s/%s", VIDEO_DIR, filename);
    snprintf(tmp_filepath, sizeof(tmp_filepath), "%s/.%s.tmp", VIDEO_DIR, filename);

    // Remove a stale temp file from a previous interrupted upload attempt.
    unlink(tmp_filepath);
    
    // Log heap status before allocation
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Heap before upload: Internal=%zu KB, PSRAM=%zu KB", 
             free_internal / 1024, free_psram / 1024);
    
    // Open temp file for writing
    FILE *file = fopen(tmp_filepath, "wb");
    if (!file) {
        xSemaphoreGive(sd_mutex);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Cannot create file\"}");
        return ESP_OK;
    }
    
    // Allocate large buffer from PSRAM (128KB) for faster upload
    char *buf = malloc(VIDEO_UPLOAD_BUFFER_SIZE);
    if (!buf) {
        fclose(file);
        unlink(tmp_filepath);
        xSemaphoreGive(sd_mutex);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Memory allocation failed\"}");
        return ESP_OK;
    }
    
    // Verify buffer is from PSRAM (optional debug)
    if (heap_caps_get_allocated_size(buf) > 0) {
        ESP_LOGI(TAG, "Upload buffer allocated: %d KB from %s", 
                 VIDEO_UPLOAD_BUFFER_SIZE / 1024,
                 (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < free_psram) ? "PSRAM" : "Internal RAM");
    }
    
    int remaining = req->content_len;
    int total_received = 0;
    bool write_failed = false;
    
    while (remaining > 0) {
        int recv_len = httpd_req_recv(req, buf, MIN(remaining, VIDEO_UPLOAD_BUFFER_SIZE));
        if (recv_len <= 0) {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            ESP_LOGE(TAG, "File receive failed");
            break;
        }
        
        size_t written = fwrite(buf, 1, recv_len, file);
        if (written != (size_t)recv_len) {
            ESP_LOGE(TAG, "File write failed: wrote %zu / %d bytes", written, recv_len);
            write_failed = true;
            break;
        }

        remaining -= recv_len;
        total_received += recv_len;
        
        // Log progress every 5MB (reduce overhead with large buffer)
        if (total_received % (5 * 1024 * 1024) < VIDEO_UPLOAD_BUFFER_SIZE || total_received == req->content_len) {
            ESP_LOGI(TAG, "Received %d / %d bytes", total_received, req->content_len);
        }
    }

    bool flush_failed = false;
    if (fflush(file) != 0) {
        ESP_LOGE(TAG, "Failed to flush upload temp file: errno=%d", errno);
        flush_failed = true;
    } else if (fsync(fileno(file)) != 0) {
        ESP_LOGE(TAG, "Failed to fsync upload temp file: errno=%d", errno);
        flush_failed = true;
    }

    if (fclose(file) != 0) {
        ESP_LOGE(TAG, "Failed to close upload temp file: errno=%d", errno);
        flush_failed = true;
    }

    free(buf);

    bool upload_complete = (total_received == req->content_len) && !write_failed && !flush_failed;
    if (upload_complete) {
        if (rename(tmp_filepath, filepath) != 0) {
            ESP_LOGE(TAG, "Failed to finalize upload rename %s -> %s: errno=%d",
                     tmp_filepath, filepath, errno);
            unlink(tmp_filepath);
            xSemaphoreGive(sd_mutex);
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "{\"error\":\"Cannot finalize upload\"}");
            return ESP_OK;
        }

        xSemaphoreGive(sd_mutex);
        ESP_LOGI(TAG, "File uploaded successfully: %s (%d bytes)", filename, total_received);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"success\":true}");
    } else {
        unlink(tmp_filepath);
        xSemaphoreGive(sd_mutex);
        ESP_LOGE(TAG, "Upload incomplete: %d / %d bytes", total_received, req->content_len);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Upload incomplete\"}");
    }
    
    return ESP_OK;
}

// Public handler - queues upload for async processing
static esp_err_t video_file_upload_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "POST /api/v1/video-files - queuing for worker");
    
    esp_err_t err = queue_async_request(req, video_file_upload_handler_impl);
    if (err == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"All workers busy, try again\"}");
        return ESP_OK;
    } else if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Failed to queue request\"}");
        return ESP_OK;
    }
    
    return ESP_OK;
}

// Actual delete handler (runs in worker task)
static esp_err_t video_file_delete_handler_impl(httpd_req_t *req)
{
    char filename[128];

    if (!extract_valid_filename_from_uri(req->uri, filename, sizeof(filename))) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"error\":\"Invalid filename\"}");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "DELETE /api/v1/video-files/%s (worker)", filename);

    if (xSemaphoreTake(sd_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"SD card busy\"}");
        return ESP_OK;
    }

    char filepath[300];
    snprintf(filepath, sizeof(filepath), "%s/%s", VIDEO_DIR, filename);

    if (unlink(filepath) == 0) {
        xSemaphoreGive(sd_mutex);
        ESP_LOGI(TAG, "File deleted: %s", filename);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"success\":true}");
    } else {
        xSemaphoreGive(sd_mutex);
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_sendstr(req, "{\"error\":\"File not found\"}");
    }

    return ESP_OK;
}

// Public handler - queues delete for async processing
static esp_err_t video_file_delete_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "DELETE /api/v1/video-files/* - queuing for worker");

    esp_err_t err = queue_async_request(req, video_file_delete_handler_impl);
    if (err == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "{\"error\":\"All workers busy, try again\"}");
        return ESP_OK;
    } else if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"error\":\"Failed to queue request\"}");
        return ESP_OK;
    }

    return ESP_OK;
}

esp_err_t api_video_files_register_handlers(httpd_handle_t server)
{
    ESP_LOGI(TAG, "Registering video files API handlers");
    
    // Create mutex for SD card access
    if (sd_mutex == NULL) {
        sd_mutex = xSemaphoreCreateMutex();
        if (sd_mutex == NULL) {
            ESP_LOGE(TAG, "Failed to create SD mutex");
            return ESP_FAIL;
        }
    }
    
    // Start async worker tasks
    if (async_request_queue == NULL) {
        esp_err_t err = start_async_workers();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to start async workers");
            return ESP_FAIL;
        }
    }
    
    // GET /api/v1/video-files
    httpd_uri_t list_uri = {
        .uri       = "/api/v1/video-files",
        .method    = HTTP_GET,
        .handler   = video_files_list_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &list_uri);
    
    // GET /api/v1/video-files/*
    httpd_uri_t download_uri = {
        .uri       = "/api/v1/video-files/*",
        .method    = HTTP_GET,
        .handler   = video_file_download_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &download_uri);
    
    // POST /api/v1/video-files
    httpd_uri_t upload_uri = {
        .uri       = "/api/v1/video-files",
        .method    = HTTP_POST,
        .handler   = video_file_upload_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &upload_uri);
    
    // DELETE /api/v1/video-files/*
    httpd_uri_t delete_uri = {
        .uri       = "/api/v1/video-files/*",
        .method    = HTTP_DELETE,
        .handler   = video_file_delete_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &delete_uri);
    
    ESP_LOGI(TAG, "API handlers registered successfully");
    return ESP_OK;
}
