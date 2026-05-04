#ifndef HTTP_SERVER_H
#define HTTP_SERVER_H

#include "esp_err.h"
#include "esp_http_server.h"

#define HTTP_SERVER_PORT 9080

/**
 * @brief Start HTTP server on port 9080
 * @return ESP_OK on success
 */
esp_err_t http_server_start(void);

/**
 * @brief Stop HTTP server
 */
void http_server_stop(void);

/**
 * @brief Get server handle
 * @return httpd_handle_t or NULL if not started
 */
httpd_handle_t http_server_get_handle(void);

#endif // HTTP_SERVER_H
