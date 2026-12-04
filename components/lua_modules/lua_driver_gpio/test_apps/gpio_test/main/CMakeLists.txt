idf_component_register(
    SRCS "test_gpio.c"
    EMBED_TXTFILES "lua/gpio_readback.lua" "lua/gpio_contender.lua" "../../../examples/gpio_basic.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_gpio lua_module_runtime lua_module_time unity
    WHOLE_ARCHIVE
)
