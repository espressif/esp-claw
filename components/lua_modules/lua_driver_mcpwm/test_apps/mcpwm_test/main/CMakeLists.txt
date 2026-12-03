idf_component_register(
    SRCS "test_mcpwm.c"
    EMBED_TXTFILES "lua/mcpwm_api_coverage.lua" "../../../examples/servo_sweep.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_mcpwm lua_driver_pcnt lua_module_time unity
    WHOLE_ARCHIVE
)
