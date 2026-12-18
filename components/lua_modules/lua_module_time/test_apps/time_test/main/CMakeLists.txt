idf_component_register(
    SRCS "test_time_lua.c" "test_time_sync.c"
    EMBED_TXTFILES "lua/time_basic.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_utils lua_module_time unity
    WHOLE_ARCHIVE
)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_netif_sntp_init"
    "-Wl,--wrap=esp_netif_sntp_sync_wait"
    "-Wl,--wrap=esp_netif_sntp_deinit")
