idf_component_register(
    SRCS "main.c" "adv_parse.c" "agg.c" "json_min.c" "ble_scan.c" "eth.c" "gw_config.c" "mqtt_link.c"
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_eth esp_netif esp_event esp_timer mqtt esp_https_ota
             esp_http_client app_update driver esp_app_format
)
