idf_component_register(SRCS "mosaico_integration.c"
    PRIV_REQUIRES esp_board_manager esp_mosaico_app_recovery mosaico_camera_service
    WHOLE_ARCHIVE)
