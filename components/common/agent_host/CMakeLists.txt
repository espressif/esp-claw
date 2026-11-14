idf_component_register(SRCS "src/agent_host.c" INCLUDE_DIRS "include"
    REQUIRES agent-framework claw_utils PRIV_REQUIRES freertos esp_timer)
