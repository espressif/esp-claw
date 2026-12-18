idf_component_register(
    SRCS "test_pcnt.c"
    EMBED_TXTFILES "lua/pcnt_counts.lua" "../../../examples/pcnt_count.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner esp_driver_ledc lua_driver_pcnt lua_module_time unity
    WHOLE_ARCHIVE
)
