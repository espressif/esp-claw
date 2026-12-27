idf_component_register(
    SRCS "im_test.c" "test_catalog.c" "test_gateway.c" "test_local.c" "test_lua.c" "test_session.c" "test_wechat_cipher.c"
    PRIV_REQUIRES agent_host cjson claw_agent_double claw_lua_runtime claw_test_runner claw_utils esp_timer freertos
        lua_module_im mbedtls nvs_flash unity
    WHOLE_ARCHIVE
)

# Each case scripts the Agent Host through im_test_set_agent(); NVS commits, allocations and PSA AES calls can be made to fail.
set(wrapped_symbols agent_host_session_create agent_host_session_open agent_host_session_delete agent_host_session_list
    nvs_commit calloc psa_import_key psa_cipher_update)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
