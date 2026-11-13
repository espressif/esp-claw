idf_component_register(SRCS "src/claw_scheduler.c" "src/claw_scheduler_parser.c" "src/claw_scheduler_store.c"
    INCLUDE_DIRS "include" REQUIRES claw_event_router claw_utils nvs_flash)
