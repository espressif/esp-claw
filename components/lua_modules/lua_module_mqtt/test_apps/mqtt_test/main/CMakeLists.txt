idf_component_register(
    SRCS "test_mqtt.c"
    EMBED_TXTFILES "lua/mqtt_offline.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner esp_event esp_netif lua_module_mqtt unity
    WHOLE_ARCHIVE
)
