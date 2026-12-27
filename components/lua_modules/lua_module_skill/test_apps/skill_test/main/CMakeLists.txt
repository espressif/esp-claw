idf_component_register(
    SRCS "test_skill.c"
    PRIV_REQUIRES claw_agent_double claw_lua_runtime claw_test_runner lua_module_skill unity
    WHOLE_ARCHIVE
)
