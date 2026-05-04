#ifndef API_SYSTEM_H
#define API_SYSTEM_H

#include "esp_http_server.h"

/**
 * Register system API handlers (storage info, etc.)
 */
esp_err_t api_system_register_handlers(httpd_handle_t server);

#endif // API_SYSTEM_H
