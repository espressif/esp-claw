idf_component_register(
    SRCS "test_board_manager.c"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_board_manager unity
    WHOLE_ARCHIVE
)
