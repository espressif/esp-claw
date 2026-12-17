set(trial_srcs "mosaico_trial_device.c")
if(CONFIG_LLM_TRIAL_ENABLE)
    list(APPEND trial_srcs "mosaico_trial.c" "mosaico_trial_service.c")
endif()
idf_component_register(SRCS ${trial_srcs} INCLUDE_DIRS "include"
    PRIV_REQUIRES agent_host esp_board_manager esp_app_format esp_http_client esp-tls
                  esp_security efuse esp_hw_support esp_timer mbedtls cjson claw_utils
    WHOLE_ARCHIVE)
