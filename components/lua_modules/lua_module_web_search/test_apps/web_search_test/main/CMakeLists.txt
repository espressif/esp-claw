idf_component_register(
    SRCS "test_web_search.c"
    EMBED_TXTFILES "lua/web_search_unconfigured.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_web_search unity
    WHOLE_ARCHIVE
)
