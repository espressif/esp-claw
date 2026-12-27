idf_component_register(
    SRCS "mock_v4l2_camera.c" "test_camera.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES
        "lua/camera_probe_and_errors.lua"
        "lua/camera_policy_and_wait.lua"
        "lua/camera_ipc_and_drain.lua"
        "lua/camera_stability_and_faults.lua"
        "lua/camera_perf.lua"
        "../../../examples/camera_capture.lua"
        "../../../examples/camera_stream_ipc.lua"
    PRIV_REQUIRES
        claw_hw_registry
        claw_lua_runtime
        claw_test_lua
        claw_test_runner
        esp_timer
        espressif__lua
        freertos
        lua_module_camera
        lua_module_image
        lua_module_runtime
        lua_module_storage
        lua_module_thread
        lua_module_time
        unity
    WHOLE_ARCHIVE
)
