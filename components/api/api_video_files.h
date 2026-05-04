#ifndef API_VIDEO_FILES_H
#define API_VIDEO_FILES_H

#include "esp_err.h"
#include "esp_http_server.h"

/**
 * @brief Register video files API handlers
 * 
 * Endpoints:
 * - GET /api/v1/video-files - List all video files
 * - GET /api/v1/video-files/{filename} - Download/stream video file
 * - POST /api/v1/video-files - Upload video file
 * - DELETE /api/v1/video-files/{filename} - Delete video file
 * 
 * @param server HTTP server handle
 * @return ESP_OK on success
 */
esp_err_t api_video_files_register_handlers(httpd_handle_t server);

#endif // API_VIDEO_FILES_H
