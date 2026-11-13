idf_component_register(SRCS "src/claw_agent_service.c" INCLUDE_DIRS "include"
    REQUIRES agent-framework claw_utils PRIV_REQUIRES freertos esp_timer)
