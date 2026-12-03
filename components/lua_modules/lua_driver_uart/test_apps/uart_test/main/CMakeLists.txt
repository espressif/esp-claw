idf_component_register(
    SRCS "test_uart.c"
    EMBED_TXTFILES "lua/uart_loopback.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_driver_uart lua_module_time unity
    WHOLE_ARCHIVE
)
