set(system_ui_srcs
    "src/font_assets.c"
    "src/home_network.c"
    "src/home_screen.c"
    "src/home_theme.c"
    "src/launcher.c"
    "src/launcher_icon.c"
    "src/launcher_menu.c"
    "src/system_ui.c"
    "src/system_ui_settings.c"
    "src/vibration_feedback.c"
)
if(CONFIG_SYSTEM_UI_SCENE_SUPPORT)
    list(APPEND system_ui_srcs
        "src/scene/home_activity.c"
        "src/scene/home_scene.c"
        "src/scene/lobster/home_lobster.c"
        "src/scene/lobster/lobster_meshes.c"
        "src/scene/lobster/lobster_playback.c"
        "src/scene/lobster/lobster_raster.c"
        "src/scene/lobster/lobster_scene.c"
    )
    string(LENGTH "${CONFIG_SYSTEM_UI_DEFAULT_THEME_ID}" system_ui_default_theme_len)
    # Match CLAW_THEME_ID_CAPACITY (32 bytes including the NUL terminator).
    if(system_ui_default_theme_len LESS 1 OR system_ui_default_theme_len GREATER 31 OR
       NOT CONFIG_SYSTEM_UI_DEFAULT_THEME_ID MATCHES "^[a-z0-9][a-z0-9_-]*$")
        message(FATAL_ERROR "CONFIG_SYSTEM_UI_DEFAULT_THEME_ID ('${CONFIG_SYSTEM_UI_DEFAULT_THEME_ID}') must be 1..31 bytes matching ^[a-z0-9][a-z0-9_-]*$")
    endif()
endif()

idf_component_register(
    SRCS
        ${system_ui_srcs}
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
