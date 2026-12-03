idf_component_register(
    SRCS "test_system.c"
    EMBED_TXTFILES "lua/system_contract.lua" "../../../examples/system_info.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_utils lua_module_system unity
    WHOLE_ARCHIVE
)
