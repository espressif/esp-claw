idf_component_register(
    SRCS "test_ledc.c"
    EMBED_TXTFILES "lua/ledc_resources.lua" "../../../examples/ledc_fade.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_test_probe lua_driver_ledc lua_module_time unity
    WHOLE_ARCHIVE
)
