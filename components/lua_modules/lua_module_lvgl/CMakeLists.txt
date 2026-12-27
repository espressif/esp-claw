if(IDF_TARGET STREQUAL "linux")
    # espressif/esp_lv_eaf_player needs esp_mm; the headless player shared with the web simulator keeps settings only.
    set(platform_srcs "headless/lv_eaf_headless.c")
    set(platform_include_dirs "headless")
    set(eaf_requires "")
else()
    set(platform_srcs "")
    set(platform_include_dirs "")
    set(eaf_requires esp_lv_eaf_player)
endif()

idf_component_register(
    SRCS
        ${platform_srcs}
        "src/lua_module_lvgl.c"
        "src/lua_lvgl_anim.c"
        "src/lua_lvgl_image.c"
        "src/lua_lvgl_line.c"
        "src/lua_lvgl_demos.c"
        "src/lua_lvgl_events.c"
        "src/lua_lvgl_eaf.c"
        "src/lua_lvgl_font.c"
        "src/lua_lvgl_layout.c"
        "src/lua_lvgl_methods.c"
        "src/lua_lvgl_object.c"
        "src/lua_lvgl_parse.c"
        "src/lua_lvgl_runtime.c"
        "src/lua_lvgl_diagnostics.c"
        "src/lua_lvgl_style.c"
        "src/lua_lvgl_symbols.c"
        "src/lua_lvgl_value.c"
        "src/lua_lvgl_widgets_core.c"
        "src/lua_lvgl_widgets_data.c"
        "src/lua_lvgl_widgets_nav.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
        ${platform_include_dirs}
    REQUIRES
        claw_lua_runtime
    PRIV_REQUIRES
        claw_utils
        lua_module_image
        lua_module_display
        display_service
        ${eaf_requires}
        esp_timer
        lvgl
)
