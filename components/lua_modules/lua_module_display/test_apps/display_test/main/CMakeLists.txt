idf_component_register(
    SRCS "test_display.c"
    EMBED_TXTFILES "../../../test/display_contract.lua" "../../../test/display_busy_contract.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner display_service lua_module_display lua_module_system lua_module_time unity
    WHOLE_ARCHIVE
)
