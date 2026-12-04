idf_component_register(
    SRCS "test_rmt.c"
    EMBED_TXTFILES "lua/rmt_same_pin.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_rmt unity
    WHOLE_ARCHIVE
)
