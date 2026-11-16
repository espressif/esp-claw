idf_component_register(SRCS "mosaico_integration.c"
    PRIV_INCLUDE_DIRS "${PROJECT_DIR}/main"
    PRIV_REQUIRES esp_mosaico_app_recovery esp_iris nvs_flash
    WHOLE_ARCHIVE)
