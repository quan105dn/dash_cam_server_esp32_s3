idf_component_register(SRCS "wifi_ap.c" "http_server.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_wifi esp_netif esp_http_server nvs_flash lwip api ui)
