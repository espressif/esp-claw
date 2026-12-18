idf_component_register(
    SRCS "wifi_settings.c"
        "wifi_manager.c"
    INCLUDE_DIRS
        "include"
    REQUIRES settings
        esp_event
        esp_netif
        esp_timer
        esp_wifi
        freertos
)
