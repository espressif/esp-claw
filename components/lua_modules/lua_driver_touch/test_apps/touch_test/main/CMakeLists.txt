idf_component_register(
    SRCS "test_touch.c"
    EMBED_TXTFILES "lua/touch_cases.lua" "../../../examples/touch_read.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_touch lua_module_time touch_sensor_lowlevel unity
    WHOLE_ARCHIVE
)
