idf_component_register(SRCS "mosaico_integration.c" "mosaico_diagnostics.c"
    PRIV_INCLUDE_DIRS "${PROJECT_DIR}/main"
    PRIV_REQUIRES esp_mosaico_app_recovery esp_iris nvs_flash esp_system esp_libc esp_timer espressif__cjson
    WHOLE_ARCHIVE)
