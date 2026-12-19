idf_component_register(
    SRCS "test_board_manager.c"
    EMBED_TXTFILES
        "lua/display_shape_geometry.lua"
        "../../../lib/display_shape.lua"
        "../../../examples/board_layout.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_board_manager unity
    WHOLE_ARCHIVE
)
