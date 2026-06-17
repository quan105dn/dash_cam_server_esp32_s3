idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES storage network api nvs_flash esp_app_format)
