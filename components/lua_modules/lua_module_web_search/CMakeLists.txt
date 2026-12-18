idf_component_register(
    SRCS "src/web_search_settings.c"
 "src/lua_module_web_search.c" INCLUDE_DIRS "src" REQUIRES settings claw_lua_runtime lua_module_http)
