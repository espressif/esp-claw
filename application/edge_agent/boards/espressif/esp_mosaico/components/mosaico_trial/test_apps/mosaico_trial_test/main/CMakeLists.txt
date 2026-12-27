set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../../../../../..")

idf_component_register(
    SRCS "test_trial.c"
         "mock_task.c"
         "../../../mosaico_trial_service.c"
         "${REPO_ROOT}/components/runtime/agent_host/src/llm_settings.c"
    PRIV_INCLUDE_DIRS "../../../include"
                      "${REPO_ROOT}/agent-framework/crates/claw-cabi/include"
                      "${REPO_ROOT}/components/runtime/agent_host/include"
    PRIV_REQUIRES claw_test_runner claw_utils settings unity
    WHOLE_ARCHIVE
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CONFIG_LLM_TRIAL_ENABLE=1
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-parameter)

set(wrapped_symbols
    claw_task_create
    claw_task_delete
    esp_err_to_name
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
