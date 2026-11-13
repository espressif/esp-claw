set(srcs "src/claw_im_attachment.c" "src/im_http.c")
if(CONFIG_APP_CLAW_IM_TG)
    list(APPEND srcs "src/claw_im_tg.c" "src/tg_http.c" "src/tg_inbound.c")
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include"
    REQUIRES claw_im_gateway claw_utils esp_http_client esp_timer esp_hw_support mbedtls cjson)
