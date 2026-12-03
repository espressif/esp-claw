set(srcs "test_app_main.c")
set(priv_requires claw_lua_runtime claw_test_runner espressif__cjson esp_timer lua_module_time lua_module_thread unity)
if(NOT IDF_TARGET STREQUAL "linux")
    list(APPEND srcs "thread_test_isr.c")
    list(APPEND priv_requires esp_driver_gptimer)
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    EMBED_TXTFILES
        "lua/blocking_recv.lua"
        "lua/child_a.lua"
        "lua/child_b.lua"
        "lua/consumer.lua"
        "lua/echo_child.lua"
        "lua/harness.lua"
        "lua/lock_holder.lua"
        "lua/lock_waiter.lua"
        "lua/producer.lua"
        "lua/sync_echo.lua"
        "lua/thread_ipc_benchmark.lua"
        "lua/thread_ipc_cancel_latency.lua"
    PRIV_REQUIRES ${priv_requires}
    WHOLE_ARCHIVE
)
