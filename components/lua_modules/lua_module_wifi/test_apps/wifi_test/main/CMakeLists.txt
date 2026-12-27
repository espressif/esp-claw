idf_component_register(
    SRCS "test_wifi.c"
    EMBED_TXTFILES "lua/wifi_contract.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner esp_event esp_netif lua_module_wifi unity wifi_manager
    WHOLE_ARCHIVE
)

foreach(symbol esp_timer_create esp_timer_start_once esp_wifi_set_config esp_wifi_connect esp_wifi_disconnect)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
