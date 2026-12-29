idf_component_register(
    SRCS "main.c" "payload.c" "tag_config.c" "battery.c" "prov.c"
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_adc driver mbedtls esp_app_format
)
