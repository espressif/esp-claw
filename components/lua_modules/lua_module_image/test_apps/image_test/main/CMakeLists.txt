idf_component_register(
    SRCS "frame_probe.c" "test_image.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "lua/frame_transfer.lua" "lua/frame_transform.lua" "lua/jpeg_codec.lua" "lua/image_png_roundtrip.lua"
                   "lua/image_file_convert.lua" "lua/image_ipc_relay.lua" "lua/frame_finalizer.lua" "lua/image_memory.lua"
                   "../../../examples/image_transform_save.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_lua claw_test_runner espressif__lua lua_module_image lua_module_runtime
                  lua_module_storage lua_module_thread lua_module_time unity
    WHOLE_ARCHIVE
)
