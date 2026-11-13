idf_component_register(SRCS "src/lua_module_im.c" INCLUDE_DIRS "src"
    REQUIRES claw_im_gateway claw_im_session claw_lua_runtime esp_timer)
