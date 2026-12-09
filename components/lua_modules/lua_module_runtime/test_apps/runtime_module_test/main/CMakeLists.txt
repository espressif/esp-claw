idf_component_register(
    SRCS "test_runtime_module.c"
    EMBED_TXTFILES "../../../lib/agent_test.lua" "../../../lib/arg_schema.lua" "../../../lib/sh.lua"
                   "../../../lib/sh/core.lua" "../../../lib/sh/files.lua" "../../../lib/sh/text.lua"
                   "../../../lib/sh/system.lua" "../../../lib/sh/net.lua"
                   "lua/runtime_preflight.lua" "lua/development_suite.lua"
    PRIV_REQUIRES claw_hw_registry claw_test_lua claw_test_runner claw_utils lua_module_json lua_module_runtime
                  lua_module_storage lua_module_system lua_module_time unity
    WHOLE_ARCHIVE
)
