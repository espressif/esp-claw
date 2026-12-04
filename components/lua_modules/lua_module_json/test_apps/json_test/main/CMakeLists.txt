idf_component_register(
    SRCS "test_json.c"
    EMBED_TXTFILES "lua/json_roundtrip.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_json unity
    WHOLE_ARCHIVE
)
