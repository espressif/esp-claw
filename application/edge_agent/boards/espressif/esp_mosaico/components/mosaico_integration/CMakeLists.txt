idf_component_register(SRCS "mosaico_integration.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES claw_utils esp_board_manager esp-mosaico-bsp gen_bmgr_codes mosaico_camera_service mosaico_nand_storage
    WHOLE_ARCHIVE)
