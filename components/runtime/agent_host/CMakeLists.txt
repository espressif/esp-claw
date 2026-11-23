idf_component_register(
    SRCS "src/agent_host.c" "src/agent_host_mailbox.c" "src/agent_host_console.c" "src/agent_host_router_event.c" "src/llm_settings.c"
    INCLUDE_DIRS "include"
    REQUIRES agent-framework claw_utils settings
    PRIV_REQUIRES freertos esp_timer console cjson)
