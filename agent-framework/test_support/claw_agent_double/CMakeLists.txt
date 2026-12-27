idf_component_register(
    SRCS "claw_agent_double.c"
    INCLUDE_DIRS "include"
    REQUIRES agent-framework freertos
)

# Every caller of these functions reaches the double; on chips the Rust archive stays linked but unused.
set(wrapped_symbols claw_agent_session_create claw_agent_session_open claw_agent_session_list claw_agent_session_submit
    claw_agent_session_input_begin claw_agent_session_input_poll claw_agent_session_input_cancel
    claw_agent_session_interrupt claw_agent_session_cancel claw_agent_session_respond claw_agent_session_close
    claw_agent_session_delete claw_agent_session_receive claw_agent_session_read_history
    claw_agent_history_free claw_agent_event_free claw_agent_skills_reload
    claw_agent_skills_list claw_agent_skills_catalog claw_agent_skill_document claw_agent_skill_id_is_valid
    claw_agent_skill_publish claw_agent_skill_remove claw_agent_try_get_active_subagents)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
