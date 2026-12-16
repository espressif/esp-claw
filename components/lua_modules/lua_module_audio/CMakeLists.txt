set(audio_endpoint_sources "src/audio_endpoints_unavailable.c")
if(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    set(audio_endpoint_sources "src/audio_input.c" "src/audio_output.c")
endif()

idf_component_register(
    SRCS
        "src/audio_tap.c"
        "src/audio_meter.c"
        "src/audio_spectrum.c"
        "src/audio_converter.c"
        "src/audio_common.c"
        "src/audio_service.c"
        "src/audio_reader.c"
        "src/audio_encoding.c"
        "src/audio_writer.c"
        "src/audio_encoder.c"
        "src/audio_decoder.c"
        ${audio_endpoint_sources}
        "src/audio_pcm.c"
        "src/audio_player.c"
        "src/audio_sampler.c"
        "src/audio_uri.c"
        "src/lua_module_audio.c"
    INCLUDE_DIRS
        "src"
    REQUIRES
        claw_lua_runtime
        driver
)
