idf_component_register(
    SRCS "test_event.c" "test_jpeg.c" "test_lifecycle.c" "test_png.c" "test_restart.c" "test_task_probe.c"
    PRIV_REQUIRES claw_utils claw_test_runner esp_rom esp_timer unity
    WHOLE_ARCHIVE
)

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=strdup"
    "-Wl,--wrap=claw_task_create"
    "-Wl,--wrap=claw_task_delete"
    "-Wl,--wrap=esp_restart")
