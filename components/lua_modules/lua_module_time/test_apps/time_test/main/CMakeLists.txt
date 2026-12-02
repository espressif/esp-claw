idf_component_register(
    SRCS "test_time_sync.c"
    PRIV_REQUIRES lua_module_time claw_test_runner unity
    WHOLE_ARCHIVE
)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_netif_sntp_init"
    "-Wl,--wrap=esp_netif_sntp_sync_wait"
    "-Wl,--wrap=esp_netif_sntp_deinit")
