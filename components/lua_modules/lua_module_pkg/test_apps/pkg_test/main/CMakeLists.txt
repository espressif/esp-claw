idf_component_register(
    SRCS "test_pkg.c" "test_pkg_fakes.c"
    EMBED_TXTFILES "lua/pkg_basic.lua"
    PRIV_REQUIRES claw_bundle claw_test_lua claw_test_runner claw_utils cjson esp_rom lua_module_pkg mbedtls unity
    WHOLE_ARCHIVE
)
