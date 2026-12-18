idf_component_register(
    SRCS "src/claw_hw_registry.c" "src/claw_hw_registry_console.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos log
    PRIV_REQUIRES console)
