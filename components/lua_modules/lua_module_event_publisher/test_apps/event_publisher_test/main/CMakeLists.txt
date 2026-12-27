idf_component_register(
    SRCS "test_event_publisher.c"
    EMBED_TXTFILES "lua/event_envelope_rejects.lua" "../../../examples/llm_analyze_trigger.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner freertos lua_module_event_publisher lua_module_router unity
    WHOLE_ARCHIVE
)
