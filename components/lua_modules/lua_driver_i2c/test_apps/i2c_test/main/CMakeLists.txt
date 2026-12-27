idf_component_register(
    SRCS "test_i2c.c"
    EMBED_TXTFILES "lua/i2c_scan_rw.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_i2c unity
    WHOLE_ARCHIVE
)
