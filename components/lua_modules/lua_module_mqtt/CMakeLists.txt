idf_component_register(
    SRCS "src/lua_module_mqtt.c"
    INCLUDE_DIRS "src"
    REQUIRES claw_lua_runtime mqtt mbedtls freertos
)
