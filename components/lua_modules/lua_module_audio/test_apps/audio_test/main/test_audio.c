/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "audio_hub.h"
#include "audio_test_codec.h"
#include "claw_lua_module.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_module_audio.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "lua_module_time.h"
#include "unity.h"

#define AUDIO_TEST_OUTPUT_WAIT_MS 500
#define AUDIO_TEST_IPC_SECONDS    2
#define AUDIO_TEST_ARGS_BYTES     64

CLAW_TEST_LUA_EMBEDDED(audio_cases_lua);
CLAW_TEST_LUA_EMBEDDED(audio_ipc_pcm_lua);
CLAW_TEST_LUA_EMBEDDED(audio_play_stop_replay_lua);
CLAW_TEST_LUA_EMBEDDED(audio_sample_player_lua);
CLAW_TEST_LUA_EMBEDDED(audio_analyzer_lua);
CLAW_TEST_LUA_EMBEDDED(audio_device_tone_lua);
CLAW_TEST_LUA_EMBEDDED(audio_record_play_aac_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("audio_cases.lua", audio_cases_lua),
    CLAW_TEST_LUA_SCRIPT("audio_ipc_pcm.lua", audio_ipc_pcm_lua),
    CLAW_TEST_LUA_SCRIPT("audio_play_stop_replay.lua", audio_play_stop_replay_lua),
    CLAW_TEST_LUA_SCRIPT("audio_sample_player.lua", audio_sample_player_lua),
    CLAW_TEST_LUA_SCRIPT("audio_analyzer.lua", audio_analyzer_lua),
    CLAW_TEST_LUA_SCRIPT("audio_device_tone.lua", audio_device_tone_lua),
    CLAW_TEST_LUA_SCRIPT("audio_record_play_aac.lua", audio_record_play_aac_lua),
};

static int lua_audio_test_stats(lua_State *L)
{
    lua_newtable(L);
    lua_pushinteger(L, audio_test_codec_output_bytes());
    lua_setfield(L, -2, "output_write_bytes");
    lua_pushinteger(L, audio_test_codec_input_bytes());
    lua_setfield(L, -2, "input_read_bytes");
    return 1;
}

static int lua_audio_test_wait_output(lua_State *L)
{
    lua_Integer minimum = luaL_checkinteger(L, 1);
    luaL_argcheck(L, minimum > 0, 1, "expected positive byte count");
    TickType_t start = xTaskGetTickCount();
    while (audio_test_codec_output_bytes() < (uint32_t)minimum && xTaskGetTickCount() - start < pdMS_TO_TICKS(AUDIO_TEST_OUTPUT_WAIT_MS) &&
            !claw_lua_runtime_stop_requested(L)) {
        vTaskDelay(1);
    }
    lua_pushboolean(L, audio_test_codec_output_bytes() >= (uint32_t)minimum);
    return 1;
}

static int luaopen_audio_test(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"stats", lua_audio_test_stats},
        {"wait_output", lua_audio_test_wait_output},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_audio_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_storage_register(runtime, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_thread_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_time_register(runtime, NULL);
    }
    return err == ESP_OK ? claw_lua_runtime_register_module(runtime, "audio_test", luaopen_audio_test, NULL, NULL) : err;
}

void claw_test_case_setup(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, audio_test_codec_create());
    audio_hub_config_t hub = AUDIO_HUB_DEFAULT_CONFIG();
    hub.mixer.sample_rate = hub.capture.sample_rate = AUDIO_TEST_CODEC_SAMPLE_RATE;
    hub.mixer.channels = hub.capture.channels = AUDIO_TEST_CODEC_CHANNELS;
    hub.mixer.bits = hub.capture.bits = AUDIO_TEST_CODEC_BITS;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_start(&hub));
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    // Lua handles hold hub tracks and subscribers, so the runtime goes before the hubs and the hubs before the codecs.
    esp_err_t err = claw_test_lua_end();
    esp_err_t hub_err = audio_hub_stop();
    audio_test_codec_destroy();
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(ESP_OK, hub_err);
}

static void expect_case(const char *name)
{
    char args[AUDIO_TEST_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"case\":\"%s\"}", name) < (int)sizeof(args));
    claw_test_lua_expect_file("audio_cases.lua", args, CLAW_LUA_JOB_DONE, " ok");
}

TEST_CASE("audio rejects invalid device options", "[audio]")
{
    expect_case("invalid_args");
}

TEST_CASE("audio output sets volume and mute and reaches the codec", "[audio]")
{
    expect_case("output_device");
}

TEST_CASE("audio input sets volume and reads from the capture hub", "[audio]")
{
    expect_case("input_device");
}

TEST_CASE("audio player keeps its output busy until closed", "[audio]")
{
    expect_case("player_lifecycle");
}

TEST_CASE("audio analyzer reads level and spectrum", "[audio]")
{
    expect_case("analyzer");
}

TEST_CASE("audio recorder writes a WAV file", "[audio]")
{
    expect_case("recorder_wav");
}

TEST_CASE("audio sample_player mixes voices and owns its output", "[audio]")
{
    claw_test_lua_expect_file("audio_sample_player.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio player stops a WAV early and replays it", "[audio]")
{
    claw_test_lua_expect_file("audio_play_stop_replay.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio input streams PCM into an IPC buffer and reports overruns", "[audio]")
{
    char args[AUDIO_TEST_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"seconds\":%d}", AUDIO_TEST_IPC_SECONDS) < (int)sizeof(args));
    claw_test_lua_expect_file("audio_ipc_pcm.lua", args, CLAW_LUA_JOB_DONE, "slow_consumer_dropped_bytes");
}

TEST_CASE("audio_analyzer example reads level and spectrum", "[audio][example]")
{
    claw_test_lua_expect_file("audio_analyzer.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio_device_tone example plays tones", "[audio][example]")
{
    claw_test_lua_expect_file("audio_device_tone.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio_record_play_aac example records and plays back AAC", "[audio][example]")
{
    claw_test_lua_expect_file("audio_record_play_aac.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}
