idf_component_register(
    SRCS "test_net.c"
    EMBED_TXTFILES "lua/net_loopback.lua" "../../../examples/net_diagnose.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner esp_event esp_netif lua_module_net unity
    WHOLE_ARCHIVE
)
