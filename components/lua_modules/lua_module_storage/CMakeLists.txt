idf_component_register(
    SRCS
        "src/lua_module_storage.c"
        "src/storage_context.c"
        "src/storage_text.c"
        "src/storage_sha.c"
        "src/storage_read_lines.c"
        "src/storage_grep.c"
        "src/storage_edit.c"
    INCLUDE_DIRS
        "src"
    REQUIRES
        claw_lua_runtime
        claw_utils
        nvs_flash
    PRIV_REQUIRES mbedtls
)
