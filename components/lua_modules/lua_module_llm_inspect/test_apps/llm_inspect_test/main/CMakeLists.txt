idf_component_register(
    SRCS "test_providers.c"
    PRIV_REQUIRES lua_module_llm_inspect claw_test_runner unity
    WHOLE_ARCHIVE
)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=llm_inspect_media_load"
    "-Wl,--wrap=llm_inspect_http_post_json")
