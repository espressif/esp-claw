idf_component_register(
    SRCS "test_console_owner.c"
    PRIV_REQUIRES claw_console claw_test_runner claw_utils console esp_stdio esp_timer unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    write
    rename
    claw_paths_get
    claw_paths_join
    claw_task_create
    claw_task_delete
    esp_timer_get_time
    esp_err_to_name
    esp_console_cmd_register
    esp_console_init
    esp_console_deinit
    esp_console_register_help_command
    esp_console_deregister_help_command
    esp_console_run
    esp_console_get_completion
    esp_console_get_hint
    esp_stdio_install_io_driver
    esp_stdio_uninstall_io_driver
    linenoiseSetReadFunction
    linenoiseSetReadCharacteristics
    linenoiseSetDumbMode
    linenoiseProbe
    linenoiseSetMultiLine
    linenoiseSetCompletionCallback
    linenoiseSetHintsCallback
    linenoiseSetMaxLineLen
    linenoiseHistorySetMaxLen
    linenoiseHistoryAdd
    linenoiseHistoryFree
    linenoise
    linenoiseFree
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
