idf_component_register(
    SRCS "test_led_strip.c"
    EMBED_TXTFILES "lua/led_strip_frames.lua" "../../../examples/led_strip_rainbow.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_pcnt lua_module_led_strip lua_module_time unity
    WHOLE_ARCHIVE
)
