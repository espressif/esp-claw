set(srcs "src/claw_im_attachment.c" "src/im_http.c")
if(CONFIG_CLAW_IM_TG)
    list(APPEND srcs "src/claw_im_tg.c" "src/tg_http.c" "src/tg_inbound.c")
endif()
if(CONFIG_CLAW_IM_FEISHU)
    list(APPEND srcs "src/feishu_frame.c" "src/feishu_api.c" "src/feishu_media.c"
        "src/claw_im_feishu.c" "src/feishu_ws.c" "src/feishu_inbound.c" "src/feishu_post.c")
endif()
if(CONFIG_CLAW_IM_WECHAT)
    list(APPEND srcs "src/wechat_cipher.c" "src/wechat_http.c" "src/wechat_upload.c" "src/wechat_download.c"
        "src/wechat_api.c" "src/wechat_send.c" "src/claw_im_wechat_qr.c" "src/wechat_qr_worker.c"
        "src/claw_im_wechat.c" "src/wechat_chats.c" "src/wechat_message.c" "src/wechat_inbound.c")
endif()
set(platform_dependencies)
if(CONFIG_CLAW_IM_QQ)
    list(APPEND srcs "src/claw_im_qq.c" "src/qq_http.c" "src/qq_inbound.c" "src/qq_ws.c")
    list(APPEND platform_dependencies esp_websocket_client)
endif()
if(CONFIG_CLAW_IM_FEISHU AND NOT CONFIG_CLAW_IM_QQ)
    list(APPEND platform_dependencies esp_websocket_client)
endif()
list(APPEND srcs
    "src/lua_module_im.c"
    "src/claw_im_gateway.c"
    "src/claw_im_host.c"
    "src/claw_im_local.c"
    "src/claw_im_session.c"
    "src/claw_im_catalog.c"
    "src/claw_im_session_command.c"
)
idf_component_register(
    SRCS "src/telegram_settings.c" "src/qq_settings.c" "src/feishu_settings.c" "src/wechat_settings.c"
 ${srcs} INCLUDE_DIRS "src"
    REQUIRES settings claw_lua_runtime agent_host claw_utils agent-framework nvs_flash
        esp_http_client esp_timer esp_hw_support freertos mbedtls cjson ${platform_dependencies})
