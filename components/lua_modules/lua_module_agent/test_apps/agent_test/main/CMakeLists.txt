idf_component_register(
    SRCS "test_agent_session.c"
    PRIV_REQUIRES agent_host claw_agent_double claw_lua_runtime claw_test_runner lua_module_agent unity
    WHOLE_ARCHIVE
)
