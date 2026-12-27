idf_component_register(
    SRCS "test_router.c"
    PRIV_REQUIRES lua_module_router lua_module_event_publisher claw_lua_runtime claw_utils console claw_test_runner unity
    WHOLE_ARCHIVE
)

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rename" "-Wl,--wrap=mkdir")
