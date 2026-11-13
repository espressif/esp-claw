idf_component_register(SRCS "src/claw_im_attachment.c" INCLUDE_DIRS "include"
    REQUIRES claw_im_gateway claw_utils esp_http_client esp_timer esp_hw_support mbedtls cjson)
