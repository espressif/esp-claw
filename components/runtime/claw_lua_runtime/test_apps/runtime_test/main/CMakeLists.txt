set(srcs "test_registry.c" "test_runtime.c" "test_value.c" "test_wait.c")
set(wraps "claw_task_create" "esp_timer_get_time" "mkdir")
if(IDF_TARGET STREQUAL "linux")
    # The console case captures stdout through dup2(), which only the host libc supports.
    list(APPEND srcs "test_console.c")
    list(APPEND wraps "esp_console_cmd_register" "claw_lua_runtime_submit" "claw_lua_runtime_wait" "claw_lua_runtime_get"
         "claw_lua_runtime_list" "claw_lua_runtime_tail" "claw_lua_runtime_cancel" "claw_lua_runtime_job_state")
endif()

set(priv_reqs claw_lua_runtime claw_test_runner claw_utils console espressif__cjson espressif__lua esp_timer lua_module_thread unity)
if(NOT IDF_TARGET STREQUAL "linux")
    list(APPEND priv_reqs esp_driver_gptimer)
endif()

idf_component_register(
    SRCS ${srcs}
    EMBED_TXTFILES "lua/environment.lua"
    PRIV_REQUIRES ${priv_reqs}
    WHOLE_ARCHIVE
)

foreach(symbol ${wraps})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
