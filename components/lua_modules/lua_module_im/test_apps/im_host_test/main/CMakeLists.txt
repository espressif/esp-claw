idf_component_register(
    SRCS "test_im_host.c"
    PRIV_REQUIRES agent_host claw_agent_double claw_test_runner lua_module_im unity
    WHOLE_ARCHIVE
)

# claw_im_host composes these services and backends; each is replaced so the composition is observed in isolation.
set(wrapped_symbols agent_host_add_observer agent_host_remove_observer agent_host_session_operation agent_host_session_respond_im
    claw_im_session_create claw_im_session_delete claw_im_session_clear_input_request claw_im_session_clear_session_input
    claw_im_session_mark_closed claw_im_session_forget claw_im_session_publish_message claw_im_session_get_input_request
    claw_im_catalog_create claw_im_catalog_delete claw_im_catalog_notify
    claw_im_gateway_create claw_im_gateway_stop claw_im_gateway_delete
    claw_im_wechat_qr_create claw_im_wechat_qr_stop claw_im_wechat_qr_delete)
foreach(backend tg qq feishu wechat local)
    list(APPEND wrapped_symbols claw_im_${backend}_create claw_im_${backend}_start claw_im_${backend}_stop claw_im_${backend}_delete)
endforeach()
list(APPEND wrapped_symbols claw_im_tg_set_token claw_im_qq_set_credentials claw_im_feishu_set_credentials claw_im_wechat_set_client)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
