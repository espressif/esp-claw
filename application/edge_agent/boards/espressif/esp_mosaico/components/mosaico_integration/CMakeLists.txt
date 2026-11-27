idf_component_register(SRCS "mosaico_integration.c"
    PRIV_REQUIRES esp_board_manager esp-mosaico-bsp esp_mosaico_app_recovery gen_bmgr_codes mosaico_camera_service
    WHOLE_ARCHIVE)
