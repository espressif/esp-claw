idf_component_register(
    SRCS "test_led_strip.c"
    EMBED_TXTFILES "lua/led_strip_frames.lua"
    PRIV_REQUIRES claw_test_lua claw_test_probe claw_test_runner lua_module_led_strip unity
    WHOLE_ARCHIVE
)
