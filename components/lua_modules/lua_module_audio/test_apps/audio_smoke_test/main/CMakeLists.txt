idf_component_register(
    SRCS
        "test_app_main.c"
    INCLUDE_DIRS
        "."
    EMBED_TXTFILES
        "lua/harness.lua"
    PRIV_REQUIRES
        claw_lua_runtime
        esp_codec_dev
        esp_board_manager
        fatfs
        http_reuse
        lua_module_audio
        lua_module_storage
        audio_hub
        unity
        wear_levelling
)

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_board_manager_get_device_handle")
