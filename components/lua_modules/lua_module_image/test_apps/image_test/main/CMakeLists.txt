idf_component_register(
    SRCS "frame_probe.c" "test_image.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "lua/frame_transfer.lua" "lua/frame_transform.lua" "lua/jpeg_codec.lua"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner espressif__lua lua_module_image lua_module_thread unity
    WHOLE_ARCHIVE
)
