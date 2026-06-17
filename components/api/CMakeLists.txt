idf_component_register(SRCS "api_system.c" "api_video_files.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_http_server storage json esp_app_format)
