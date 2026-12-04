idf_component_register(
    SRCS "test_runtime_module.c"
    EMBED_TXTFILES "../../../lib/agent_test.lua" "../../../lib/arg_schema.lua" "lua/runtime_preflight.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_json lua_module_runtime unity
    WHOLE_ARCHIVE
)
