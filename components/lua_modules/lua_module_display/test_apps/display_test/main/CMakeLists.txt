idf_component_register(
    SRCS "test_display.c"
    EMBED_TXTFILES "lua/display_contract.lua" "lua/display_busy_contract.lua" "lua/display_bdf_font_contract.lua"
                   "lua/display_image_contract.lua" "lua/display_perf_contract.lua"
                   "../../../skills/bdf_font_converter/scripts/bdf_to_dfn.lua"
                   "../../../examples/display_capture.lua" "../../../examples/display_color_bars.lua"
                   "../../../examples/display_pixels_demo.lua" "../../../examples/display_shapes.lua"
                   "../../../examples/display_text_style_demo.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_lua claw_test_runner display_service lua_module_display lua_module_image
                  lua_module_json lua_module_runtime lua_module_storage lua_module_system lua_module_time unity
    WHOLE_ARCHIVE
)
