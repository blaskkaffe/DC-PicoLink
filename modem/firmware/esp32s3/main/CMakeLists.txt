idf_component_register(
    SRCS "main.c" "netbridge.c" "../../../lib/link.c"
    INCLUDE_DIRS "." "../../../lib"
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_driver_uart lwip
)
