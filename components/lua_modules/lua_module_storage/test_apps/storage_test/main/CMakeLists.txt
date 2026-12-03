idf_component_register(
    SRCS "test_storage.c"
    EMBED_TXTFILES "lua/storage_api.lua" "lua/storage_remove_tree.lua" "../../../examples/storage_save_file.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_storage unity
    WHOLE_ARCHIVE
)
