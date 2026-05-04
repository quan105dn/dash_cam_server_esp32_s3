#ifndef WIFI_AP_H
#define WIFI_AP_H

#include "esp_err.h"

// Fixed Wi-Fi AP Configuration
#define WIFI_AP_SSID     "CA-DR10CBJ_512980M10"
#define WIFI_AP_PASSWORD "512980M10_345678"
#define WIFI_AP_CHANNEL  1
#define WIFI_AP_MAX_CONN 4

/**
 * @brief Initialize Wi-Fi in AP mode with fixed configuration
 * @return ESP_OK on success
 */
esp_err_t wifi_ap_init(void);

/**
 * @brief Stop Wi-Fi AP
 */
void wifi_ap_stop(void);

/**
 * @brief Get number of connected stations
 * @return Number of connected clients
 */
int wifi_ap_get_client_count(void);

#endif // WIFI_AP_H
