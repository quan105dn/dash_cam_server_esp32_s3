#ifndef UI_HANDLERS_H
#define UI_HANDLERS_H

#include "esp_http_server.h"

/**
 * Register UI handlers (serve HTML at /)
 */
esp_err_t ui_register_handlers(httpd_handle_t server);

#endif // UI_HANDLERS_H
