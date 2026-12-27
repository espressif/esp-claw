idf_component_register(
    SRCS "test_button.c"
    EMBED_TXTFILES
        "lua/button_gestures.lua"
        "lua/button_watch_isolation.lua"
        "lua/button_backpressure.lua"
        "lua/button_errors_lifecycle.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_utils lua_module_button lua_module_json lua_module_time unity
    WHOLE_ARCHIVE
)
