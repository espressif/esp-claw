idf_component_register(
    SRCS "test_home.c"
         "../../../src/font_assets.c"
         "../../../src/home_screen.c"
         "../../../src/launcher.c"
         "../../../src/launcher_icon.c"
         "../../../src/launcher_menu.c"
         "../../../src/scene/home_activity.c"
         "../../../src/scene/home_scene.c"
         "../../../src/home_network.c"
         "../../../src/home_theme.c"
         "../../../src/system_ui_settings.c"
         "../../../src/scene/lobster/home_lobster.c"
         "../../../src/scene/lobster/lobster_meshes.c"
         "../../../src/scene/lobster/lobster_playback.c"
         "../../../src/scene/lobster/lobster_raster.c"
         "../../../src/scene/lobster/lobster_scene.c"
    INCLUDE_DIRS "../../../include" "../../../src" "../../../src/scene" "../../../src/scene/lobster"
    PRIV_REQUIRES app_registry claw_test_runner claw_utils display_service esp_timer heap lvgl settings unity
    WHOLE_ARCHIVE
)

target_compile_options(${COMPONENT_LIB} PRIVATE -DCONFIG_SYSTEM_UI_SCENE_SUPPORT=1)

set(wrapped_symbols
    esp_random
    esp_timer_get_time
    esp_err_to_name
    heap_caps_malloc
    display_service_set_default_screen_locked
    display_service_has_exclusive_session
    app_registry_foreach
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
