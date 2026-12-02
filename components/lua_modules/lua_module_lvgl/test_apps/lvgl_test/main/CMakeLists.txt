idf_component_register(
    SRCS "test_lvgl.c"
    EMBED_TXTFILES "lua/ui_owner.lua" "lua/ui_feedback.lua" "../../../test/lvgl_events.lua" "../../../test/lvgl_widgets_test.lua"
                   "../../../test/lvgl_image_line.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner espressif__lua lua_module_lvgl lua_module_time unity
    WHOLE_ARCHIVE
)
