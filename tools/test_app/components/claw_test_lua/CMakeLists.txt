idf_component_register(
    SRCS "claw_test_lua.c"
    INCLUDE_DIRS "include"
    REQUIRES claw_lua_runtime
    PRIV_REQUIRES claw_test_runner claw_utils unity
)
