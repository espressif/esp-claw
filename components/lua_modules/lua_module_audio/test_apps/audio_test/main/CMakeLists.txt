set(audio_test_codec_source "audio_test_codec.c")
set(audio_test_board_requires "")
# Component discovery runs before sdkconfig is available.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../components/gen_bmgr_codes/CMakeLists.txt")
    list(APPEND audio_test_board_requires gen_bmgr_codes)
endif()
if(CONFIG_AUDIO_TEST_BOARD_CODEC)
    set(audio_test_codec_source "audio_test_board_codec.c")
    if(NOT audio_test_board_requires)
        message(FATAL_ERROR "Generate the board with idf.py bmgr before enabling AUDIO_TEST_BOARD_CODEC")
    endif()
endif()
set(audio_test_ui_sources "")
set(audio_test_ui_requires "")
set(audio_test_ui_scripts "")
if(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT AND CONFIG_AUDIO_TEST_DISPLAY)
    list(APPEND audio_test_ui_sources "audio_test_ui.c")
    list(APPEND audio_test_ui_requires lua_module_display display_service)
endif()

set(audio_test_board_sources "")
if(NOT audio_test_board_requires)
    list(APPEND audio_test_board_sources "audio_test_board_empty.c")
endif()
set(audio_test_hardware_sources "")
if(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    list(APPEND audio_test_hardware_sources "test_audio_hub.c" "${audio_test_codec_source}" ${audio_test_ui_sources})
endif()
idf_component_register(
    SRCS "test_audio.c" "test_audio_encoding.c" ${audio_test_hardware_sources} ${audio_test_board_sources}
    EMBED_TXTFILES "lua/audio_files.lua" "lua/audio_encoding.lua" "lua/audio_software.lua" "lua/audio_decode.lua" "lua/audio_analysis.lua" "lua/audio_pcm.lua" "lua/audio_cases.lua" "lua/audio_ipc_pcm.lua" "lua/audio_play_stop_replay.lua" "lua/audio_sample_player.lua"
                   "lua/audio_stream_decode.lua"
                   "lua/audio_production.lua"
                   "../../../examples/audio_spectrum.lua" "../../../examples/audio_device_tone.lua" "../../../examples/audio_record_play_aac.lua"
    PRIV_REQUIRES espressif__esp_audio_effects audio_hub audio_playback espressif__esp-dsp espressif__esp_audio_codec claw_test_lua claw_test_runner esp_board_manager esp_codec_dev lua_module_audio lua_module_runtime lua_module_storage
                  lua_module_thread lua_module_time ${audio_test_ui_requires} unity ${audio_test_board_requires}
    WHOLE_ARCHIVE
)

if(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT AND CONFIG_AUDIO_TEST_DISPLAY)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_lcd_panel_draw_bitmap" "-Wl,--wrap=esp_lcd_panel_io_tx_color")
endif()

if(NOT CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    # Software fixtures do not intercept codec calls.
elseif(CONFIG_AUDIO_TEST_BOARD_CODEC)
    # Count completed hardware transfers without replacing the codec or its timing.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_codec_dev_write" "-Wl,--wrap=esp_codec_dev_read")
else()
    # The production hubs resolve codecs through the board manager; the mock codec answers that lookup.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_board_manager_get_device_handle")
endif()

# Only the armed WAV fixture is faulted; close faults still release the real descriptor.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=fwrite" "-Wl,--wrap=fseek" "-Wl,--wrap=fflush" "-Wl,--wrap=fclose")

# Fault injection is confined to the protected Lua caller, never background or unrelated tasks.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=audio_work_alloc" "-Wl,--wrap=malloc" "-Wl,--wrap=calloc")
