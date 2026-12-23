set(system_ui_src_dirs "src")
if(CONFIG_SYSTEM_UI_SCENE_SUPPORT)
    list(APPEND system_ui_src_dirs "src/scene" "src/scene/lobster")
endif()

idf_component_register(
    SRC_DIRS
        ${system_ui_src_dirs}
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
    REQUIRES
        app_registry
        claw_utils
        display_service
        esp_board_manager
        esp_lcd
        esp_timer
        lvgl
        settings
    PRIV_REQUIRES
        esp_driver_ledc
)
