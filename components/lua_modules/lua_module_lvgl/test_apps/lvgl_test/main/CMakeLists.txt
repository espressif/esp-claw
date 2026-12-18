idf_component_register(
    SRCS "test_lvgl.c"
    EMBED_TXTFILES "lua/ui_owner.lua" "lua/ui_feedback.lua" "lua/lvgl_events.lua" "lua/lvgl_widgets_test.lua"
                   "lua/lvgl_image_line.lua" "lua/lvgl_pixels.lua" "../../../examples/lvgl_basic.lua" "../../../examples/lvgl_demos.lua"
                   "../../../examples/lvgl_feedback.lua" "../../../examples/lvgl_touch.lua"
                   "../../../examples/lvgl_canvas_chart.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils espressif__lua lua_module_display lua_module_image lua_module_lvgl lua_module_runtime lua_module_storage lua_module_time unity
    WHOLE_ARCHIVE
)
