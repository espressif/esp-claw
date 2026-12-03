idf_component_register(
    SRCS "test_audio.c" "audio_test_codec.c"
    EMBED_TXTFILES "lua/audio_cases.lua" "lua/audio_ipc_pcm.lua" "lua/audio_play_stop_replay.lua" "lua/audio_sample_player.lua"
                   "../../../examples/audio_analyzer.lua" "../../../examples/audio_device_tone.lua" "../../../examples/audio_record_play_aac.lua"
    PRIV_REQUIRES audio_hub claw_test_lua claw_test_runner esp_board_manager esp_codec_dev lua_module_audio lua_module_runtime lua_module_storage
                  lua_module_thread lua_module_time unity
    WHOLE_ARCHIVE
)

# The production hubs resolve codecs through the board manager; the mock codec answers that lookup.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_board_manager_get_device_handle")
