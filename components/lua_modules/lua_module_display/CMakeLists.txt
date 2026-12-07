set(priv_requires claw_utils display_service esp_timer lua_module_image)
# PPA scaling only exists on chips; display_accel.c falls back to software elsewhere.
if(NOT IDF_TARGET STREQUAL "linux")
    list(APPEND priv_requires esp_driver_ppa esp_mm)
endif()

idf_component_register(
    SRCS
        "src/display_accel.c"
        "src/display_diff.c"
        "src/display_dirty.c"
        "src/display_core.c"
        "src/display_presenter.c"
        "src/lua_display_context.c"
        "src/lua_display_image.c"
        "src/lua_display_input.c"
        "src/lua_display_mesh.c"
        "src/lua_display_paint.c"
        "src/lua_display_path.c"
        "src/lua_display_profile.c"
        "src/lua_display_screen.c"
        "src/lua_display_surface.c"
        "src/lua_display_text.c"
        "src/lua_module_display.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
    REQUIRES
        canvas2d
        claw_lua_runtime
    PRIV_REQUIRES
        ${priv_requires}
)
