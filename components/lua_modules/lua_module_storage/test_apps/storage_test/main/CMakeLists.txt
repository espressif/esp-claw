idf_component_register(
    SRCS "test_storage.c"
    EMBED_TXTFILES "lua/storage_api.lua" "lua/storage_remove_tree.lua" "../../../examples/storage_save_file.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_utils lua_module_storage lua_module_system unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    claw_restart_request
    claw_restart_request_committed
    claw_restart_cancel
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
