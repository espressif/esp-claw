idf_component_register(
    SRCS "test_adc.c"
    EMBED_TXTFILES "lua/adc_read.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_adc unity
    WHOLE_ARCHIVE
)
