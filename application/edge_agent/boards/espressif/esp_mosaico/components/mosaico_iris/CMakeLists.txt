idf_component_register(SRCS "mosaico_iris.c"
    PRIV_REQUIRES esp_mosaico_app_recovery esp_system mosaico_integration
    WHOLE_ARCHIVE)
