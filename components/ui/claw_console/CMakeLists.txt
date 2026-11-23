idf_component_register(
    SRCS "src/claw_console.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES console esp_stdio esp_timer claw_utils
)
