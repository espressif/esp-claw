idf_component_register(
    SRCS "scheduler_test.c" "test_lifecycle.c" "test_lua.c" "test_parser.c" "test_persistence.c"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils cjson esp_timer freertos lua_module_scheduler nvs_flash unity
    WHOLE_ARCHIVE
)

# The wall clock only moves when a case advances it; NVS commits and renames can be made to fail.
set(wrapped_symbols gettimeofday nvs_commit rename)
if(IDF_TARGET STREQUAL "linux")
    list(APPEND wrapped_symbols mkdir)
endif()
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
