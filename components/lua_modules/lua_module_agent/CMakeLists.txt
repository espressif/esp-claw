idf_component_register(SRCS "src/lua_module_agent.c" INCLUDE_DIRS "src"
    REQUIRES claw_agent_service claw_lua_runtime)
