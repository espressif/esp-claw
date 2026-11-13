idf_component_register(
    SRCS "src/cap_skill_manage.c"
    INCLUDE_DIRS "include"
    REQUIRES claw_skill claw_cap espressif__cjson
)
