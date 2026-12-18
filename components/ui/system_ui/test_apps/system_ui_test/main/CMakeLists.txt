idf_component_register(
    SRCS "test_home.c"
         "../../../src/home_screen.c"
         "../../../src/lobster/home_lobster.c"
         "../../../src/lobster/lobster_meshes.c"
         "../../../src/lobster/lobster_playback.c"
         "../../../src/lobster/lobster_raster.c"
         "../../../src/lobster/lobster_scene.c"
    INCLUDE_DIRS "../../../include" "../../../src" "../../../src/lobster"
    PRIV_REQUIRES app_registry claw_test_runner display_service esp_timer heap lvgl unity
    WHOLE_ARCHIVE
)

target_compile_options(${COMPONENT_LIB} PRIVATE -DCONFIG_SYSTEM_UI_HOME_LOBSTER=1)

set(wrapped_symbols
    esp_random
    esp_timer_get_time
    esp_err_to_name
    heap_caps_malloc
    display_service_set_default_screen_locked
    display_service_has_exclusive_session
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
