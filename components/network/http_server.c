#include "http_server.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include <errno.h>

static const char *TAG = "http_server";
static httpd_handle_t server = NULL;

// Forward declarations from api and ui components
extern esp_err_t api_video_files_register_handlers(httpd_handle_t server);
extern esp_err_t api_system_register_handlers(httpd_handle_t server);
extern esp_err_t ui_register_handlers(httpd_handle_t server);

// Socket open callback: Optimize TCP for iOS Safari streaming
static esp_err_t http_server_socket_open_callback(httpd_handle_t hd, int sockfd)
{
    ESP_LOGI(TAG, "New socket opened: fd=%d", sockfd);
    
    // NOTE: ESP-IDF LWIP does NOT support SO_SNDBUF/SO_RCVBUF runtime changes
    // TCP buffers are controlled by compile-time config:
    //   CONFIG_LWIP_TCP_SND_BUF_DEFAULT=32768 (32KB send buffer)
    //   CONFIG_LWIP_TCP_WND_DEFAULT=32768 (32KB receive window)
    
    // Disable TCP Nagle algorithm (critical for HTTP streaming - send immediately)
    int nodelay = 1;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) == 0) {
        ESP_LOGI(TAG, "✓ Socket %d: TCP_NODELAY enabled (no buffering delay)", sockfd);
    } else {
        ESP_LOGW(TAG, "✗ Socket %d: Failed to enable TCP_NODELAY (errno=%d)", sockfd, errno);
    }
    
    // Enable TCP keep-alive (detect iOS disconnect faster)
    int keepalive = 1;
    if (setsockopt(sockfd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive)) == 0) {
        ESP_LOGI(TAG, "✓ Socket %d: SO_KEEPALIVE enabled", sockfd);
        
        // Aggressive keep-alive tuning for iOS Safari
        int keepidle = 2;   // Start probing after 2s idle (default: 7s)
        int keepintvl = 1;  // Probe interval 1s (default: 75s)
        int keepcnt = 3;    // 3 probes before giving up
        setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
        setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
        setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
        ESP_LOGI(TAG, "✓ Socket %d: TCP keep-alive tuned (idle=2s, interval=1s)", sockfd);
    } else {
        ESP_LOGW(TAG, "✗ Socket %d: Failed to enable SO_KEEPALIVE (errno=%d)", sockfd, errno);
    }
    
    ESP_LOGI(TAG, "Socket %d: Using compile-time TCP_SND_BUF=32KB, TCP_WND=32KB", sockfd);
    
    return ESP_OK;
}

esp_err_t http_server_start(void)
{
    ESP_LOGI(TAG, "Starting HTTP server on port %d", HTTP_SERVER_PORT);
    
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = HTTP_SERVER_PORT;
    config.max_uri_handlers = 15;  // Increased for video API + system API + UI
    config.max_resp_headers = 8;
    config.max_open_sockets = 12;  // Increased for async workers (6 workers + 6 client connections, LWIP_MAX_SOCKETS=16)
    config.stack_size = 24576;  // 24KB (increased for 64KB buffers + headers + margin)
    config.core_id = 1;  // Pin to Core 1 (away from Wi-Fi on Core 0)
    config.task_priority = 10;  // Higher priority (was tskIDLE_PRIORITY+5)
    config.send_wait_timeout = 60;  // 60s timeout for slow mobile clients
    config.recv_wait_timeout = 10;
    config.lru_purge_enable = true;  // Auto-close idle connections
    config.uri_match_fn = httpd_uri_match_wildcard;
    
    // *** CRITICAL FOR iOS: Socket open callback to tune TCP window ***
    config.open_fn = http_server_socket_open_callback;
    
    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(ret));
        return ret;
    }
    
    // Register API handlers
    api_video_files_register_handlers(server);
    api_system_register_handlers(server);
    
    // Register UI handlers last (so root path doesn't interfere with API)
    ui_register_handlers(server);
    
    ESP_LOGI(TAG, "HTTP server started successfully on http://192.168.1.1:9080");
    
    return ESP_OK;
}

void http_server_stop(void)
{
    if (server) {
        ESP_LOGI(TAG, "Stopping HTTP server");
        httpd_stop(server);
        server = NULL;
    }
}

httpd_handle_t http_server_get_handle(void)
{
    return server;
}
