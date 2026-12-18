/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "audio_core.h"
#include "audio_hub.h"
#include "audio_test_codec.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT && CONFIG_AUDIO_TEST_DISPLAY
#include "audio_test_ui.h"
#include "lua_module_display.h"
#endif
#include "claw_lua_module.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_module_audio.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "lua_module_time.h"
#include "unity.h"

/* Unity owns this admission context until all Lua jobs have ended. */
static audio_service_handle_t s_audio_service;
// Unity owns these gates until runtime shutdown succeeds.
static SemaphoreHandle_t s_hold_entered, s_hold_release, s_hold_left;

#define AUDIO_TEST_OUTPUT_WAIT_MS 500
#define AUDIO_TEST_IPC_SECONDS    2
#define AUDIO_TEST_ARGS_BYTES     64
#define AUDIO_TEST_JOB_TIMEOUT_MS 60000

CLAW_TEST_LUA_EMBEDDED(audio_production_lua);
CLAW_TEST_LUA_EMBEDDED(audio_files_lua);
CLAW_TEST_LUA_EMBEDDED(audio_encoding_lua);
CLAW_TEST_LUA_EMBEDDED(audio_software_lua);
CLAW_TEST_LUA_EMBEDDED(audio_decode_lua);
CLAW_TEST_LUA_EMBEDDED(audio_stream_decode_lua);
CLAW_TEST_LUA_EMBEDDED(audio_analysis_lua);
CLAW_TEST_LUA_EMBEDDED(audio_pcm_lua);
CLAW_TEST_LUA_EMBEDDED(audio_cases_lua);
CLAW_TEST_LUA_EMBEDDED(audio_ipc_pcm_lua);
CLAW_TEST_LUA_EMBEDDED(audio_play_stop_replay_lua);
CLAW_TEST_LUA_EMBEDDED(audio_sample_player_lua);
CLAW_TEST_LUA_EMBEDDED(audio_spectrum_lua);
CLAW_TEST_LUA_EMBEDDED(audio_device_tone_lua);
CLAW_TEST_LUA_EMBEDDED(audio_record_play_aac_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("audio_production.lua", audio_production_lua),
    CLAW_TEST_LUA_SCRIPT("audio_files.lua", audio_files_lua),
    CLAW_TEST_LUA_SCRIPT("audio_encoding.lua", audio_encoding_lua),
    CLAW_TEST_LUA_SCRIPT("audio_software.lua", audio_software_lua),
    CLAW_TEST_LUA_SCRIPT("audio_decode.lua", audio_decode_lua),
    CLAW_TEST_LUA_SCRIPT("audio_stream_decode.lua", audio_stream_decode_lua),
    CLAW_TEST_LUA_SCRIPT("audio_analysis.lua", audio_analysis_lua),
    CLAW_TEST_LUA_SCRIPT("audio_pcm.lua", audio_pcm_lua),
    CLAW_TEST_LUA_SCRIPT("audio_cases.lua", audio_cases_lua),
    CLAW_TEST_LUA_SCRIPT("audio_ipc_pcm.lua", audio_ipc_pcm_lua),
    CLAW_TEST_LUA_SCRIPT("audio_play_stop_replay.lua", audio_play_stop_replay_lua),
    CLAW_TEST_LUA_SCRIPT("audio_sample_player.lua", audio_sample_player_lua),
    CLAW_TEST_LUA_SCRIPT("audio_spectrum.lua", audio_spectrum_lua),
    CLAW_TEST_LUA_SCRIPT("audio_device_tone.lua", audio_device_tone_lua),
    CLAW_TEST_LUA_SCRIPT("audio_record_play_aac.lua", audio_record_play_aac_lua),
};

#define AUDIO_TEST_MAX_ALLOCATION_FAILURE 128

/* The protected call owns this borrowed task handle and clears it before returning. */
static _Atomic(TaskHandle_t) s_allocation_task;
static portMUX_TYPE s_allocation_lock = portMUX_INITIALIZER_UNLOCKED;
static size_t s_allocation_remaining;
static bool s_allocation_failed;

static bool allocation_fail(void)
{
    TaskHandle_t owner = atomic_load(&s_allocation_task);
    if (!owner || owner != xTaskGetCurrentTaskHandle() || !s_allocation_remaining) {
        return false;
    }
    if (--s_allocation_remaining) {
        return false;
    }
    s_allocation_failed = true;
    return true;
}

void *__real_audio_work_alloc(size_t bytes);
void *__real_malloc(size_t bytes);
void *__real_calloc(size_t count, size_t bytes);

void *__wrap_audio_work_alloc(size_t bytes)
{
    return bytes && allocation_fail() ? NULL : __real_audio_work_alloc(bytes);
}

void *__wrap_malloc(size_t bytes)
{
    return bytes && allocation_fail() ? NULL : __real_malloc(bytes);
}

void *__wrap_calloc(size_t count, size_t bytes)
{
    return count && bytes && allocation_fail() ? NULL : __real_calloc(count, bytes);
}

typedef struct {
    lua_Alloc allocator;
    void *ctx;
    size_t remaining;
    bool failed;
    bool active;
} lua_allocation_fault_t;

static void *lua_fault_alloc(void *ctx, void *pointer, size_t old_size, size_t size)
{
    lua_allocation_fault_t *fault = ctx;
    if (fault->active && size && (!pointer || size > old_size)) {
        if (fault->remaining && !--fault->remaining) {
            fault->failed = true;
        }
        /* Keep growth failing through Lua's emergency collection and retry. */
        if (fault->failed) {
            return NULL;
        }
    }
    return fault->allocator(fault->ctx, pointer, old_size, size);
}

static int allocation_call(lua_State *L, bool lua_fault)
{
    lua_Integer nth = luaL_checkinteger(L, 1);
    luaL_argcheck(L, nth > 0 && nth <= AUDIO_TEST_MAX_ALLOCATION_FAILURE, 1, "invalid allocation failure index");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    lua_allocation_fault_t *fault = NULL;
    if (lua_fault) {
        fault = lua_newuserdatauv(L, sizeof(*fault), 0);
        *fault = (lua_allocation_fault_t) {
            .remaining = (size_t)nth
        };
        fault->allocator = lua_getallocf(L, &fault->ctx);
        /* Native objects may retain this allocator callback until VM teardown. */
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, fault);
        lua_pop(L, 1);
    }
    taskENTER_CRITICAL(&s_allocation_lock);
    bool busy = atomic_load(&s_allocation_task) != NULL;
    if (!busy) {
        s_allocation_remaining = lua_fault ? 0 : nth;
        s_allocation_failed = false;
        atomic_store(&s_allocation_task, xTaskGetCurrentTaskHandle());
    }
    taskEXIT_CRITICAL(&s_allocation_lock);
    luaL_argcheck(L, !busy, 2, "allocation fault already active");
    if (fault) {
        fault->active = true;
        lua_setallocf(L, lua_fault_alloc, fault);
    }
    int status = lua_pcall(L, 0, LUA_MULTRET, 0);
    if (fault) {
        fault->active = false;
        lua_setallocf(L, fault->allocator, fault->ctx);
    }
    bool failed = fault ? fault->failed : s_allocation_failed;
    taskENTER_CRITICAL(&s_allocation_lock);
    atomic_store(&s_allocation_task, NULL);
    s_allocation_remaining = 0;
    taskEXIT_CRITICAL(&s_allocation_lock);
    /* Lua errors stay inside pcall until the injection owner has been cleared. */
    lua_pushboolean(L, failed); lua_insert(L, 3);
    lua_pushboolean(L, status == LUA_OK); lua_insert(L, 4);
    claw_lua_runtime_check_interrupt(L);
    return lua_gettop(L) - 2;
}

static int lua_audio_test_allocation_call(lua_State *L)
{
    return allocation_call(L, false);
}

static int lua_audio_test_lua_allocation_call(lua_State *L)
{
    return allocation_call(L, true);
}

/* Frequent sampling avoids largest-block walks, table allocation and full stack scans. */
static int lua_audio_test_heap_free(lua_State *L)
{
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return 2;
}

static int lua_audio_test_stats(lua_State *L)
{
    lua_newtable(L);
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    lua_pushinteger(L, audio_test_codec_output_bytes());
    lua_setfield(L, -2, "output_write_bytes");
    lua_pushinteger(L, audio_test_codec_input_bytes());
    lua_setfield(L, -2, "input_read_bytes");
#endif
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    lua_setfield(L, -2, "internal_free");
    lua_pushinteger(L, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    lua_setfield(L, -2, "internal_largest");
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    lua_setfield(L, -2, "psram_free");
    lua_pushinteger(L, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    lua_setfield(L, -2, "psram_largest");
    lua_pushinteger(L, uxTaskGetNumberOfTasks());
    lua_setfield(L, -2, "tasks");
    lua_pushinteger(L, uxTaskGetStackHighWaterMark(NULL));
    lua_setfield(L, -2, "job_stack_min_bytes");
#if CONFIG_AUDIO_TEST_DISPLAY
    audio_test_ui_stats_t ui = {0};
    audio_test_ui_stats(&ui);
    lua_pushinteger(L, ui.calls);
    lua_setfield(L, -2, "lcd_calls");
    lua_pushinteger(L, ui.bytes);
    lua_setfield(L, -2, "lcd_bytes");
    lua_pushinteger(L, ui.errors);
    lua_setfield(L, -2, "lcd_errors");
    lua_pushinteger(L, ui.internal_min);
    lua_setfield(L, -2, "lcd_internal_min");
    lua_pushinteger(L, ui.psram_min);
    lua_setfield(L, -2, "lcd_psram_min");
    lua_pushinteger(L, ui.tasks_peak);
    lua_setfield(L, -2, "lcd_tasks_peak");
    lua_pushinteger(L, ui.internal_largest_min); lua_setfield(L, -2, "lcd_internal_largest_min");
    lua_pushinteger(L, ui.psram_largest_min); lua_setfield(L, -2, "lcd_psram_largest_min");
    lua_pushinteger(L, ui.app_tracks_peak); lua_setfield(L, -2, "lcd_app_tracks_peak");
    lua_pushinteger(L, ui.stack_sample_errors); lua_setfield(L, -2, "lcd_stack_sample_errors");
    lua_pushinteger(L, ui.first_ms);
    lua_setfield(L, -2, "lcd_first_ms");
    lua_pushinteger(L, ui.last_ms);
    lua_setfield(L, -2, "lcd_last_ms");
#endif
    return 1;
}

static int lua_audio_test_wait_output(lua_State *L)
{
    lua_Integer minimum = luaL_checkinteger(L, 1);
    luaL_argcheck(L, minimum > 0, 1, "expected positive byte count");
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    TickType_t start = xTaskGetTickCount();
    while (audio_test_codec_output_bytes() < (uint32_t)minimum && xTaskGetTickCount() - start < pdMS_TO_TICKS(AUDIO_TEST_OUTPUT_WAIT_MS) &&
            !claw_lua_runtime_stop_requested(L)) {
        vTaskDelay(1);
    }
    lua_pushboolean(L, audio_test_codec_output_bytes() >= (uint32_t)minimum);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

static int lua_audio_test_stacks(lua_State *L)
{
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT && CONFIG_AUDIO_TEST_DISPLAY
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    esp_err_t err = claw_lua_buffer_resize(buffer, AUDIO_TEST_UI_MAX_TASKS * sizeof(audio_test_stack_stats_t));
    if (err != ESP_OK) {
        return audio_error(L, err, "no_memory");
    }
    audio_test_stack_stats_t *entries = claw_lua_buffer_data(buffer);
    size_t count = audio_test_ui_copy_stacks(entries, AUDIO_TEST_UI_MAX_TASKS);
    lua_createtable(L, count, 0);
    for (size_t i = 0; i < count; ++i) {
        lua_newtable(L);
        audio_set_number(L, "task_id", entries[i].task_id); audio_set_number(L, "priority", entries[i].priority);
        audio_set_number(L, "minimum_free_bytes", entries[i].minimum_free_bytes);
        lua_rawseti(L, -2, i + 1);
    }
    claw_lua_buffer_release(buffer);
#else
    lua_newtable(L);
#endif
    return 1;
}

static int lua_audio_test_crc(lua_State *L)
{
    size_t bytes = 0;
    const uint8_t *data = audio_bytes(L, 1, 2, 1, &bytes);
    uint32_t init = (uint32_t)luaL_optinteger(L, 3, 0);
    lua_pushinteger(L, (lua_Integer)esp_rom_crc32_le(init, data, bytes));
    return 1;
}

static int lua_audio_test_hold(lua_State *L)
{
    luaL_argcheck(L, s_hold_entered && s_hold_release && s_hold_left, 1, "hold gates unavailable");
    xSemaphoreGive(s_hold_entered);
    xSemaphoreTake(s_hold_release, portMAX_DELAY);
    xSemaphoreGive(s_hold_left);
    claw_lua_runtime_check_interrupt(L);
    return 0;
}

#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT && CONFIG_AUDIO_TEST_DISPLAY
static int lua_audio_test_fail_display(lua_State *L)
{
    (void)L;
    audio_test_ui_fail_next_color();
    return 0;
}
#endif

static int luaopen_audio_test(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"stats", lua_audio_test_stats}, {"heap_free", lua_audio_test_heap_free}, {"allocation_call", lua_audio_test_allocation_call}, {"lua_allocation_call", lua_audio_test_lua_allocation_call},
        {"stacks", lua_audio_test_stacks},
        {"crc", lua_audio_test_crc},
        {"wait_output", lua_audio_test_wait_output},
        {"hold", lua_audio_test_hold},
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT && CONFIG_AUDIO_TEST_DISPLAY
        {"fail_display", lua_audio_test_fail_display},
#endif
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_audio_register(runtime, s_audio_service);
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
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT && CONFIG_AUDIO_TEST_DISPLAY
    if (err == ESP_OK) {
        err = lua_module_display_register(runtime);
    }
#endif
    return err == ESP_OK ? claw_lua_runtime_register_module(runtime, "audio_test", luaopen_audio_test, NULL, NULL) : err;
}

void claw_test_case_setup(void)
{
    TEST_ASSERT_NULL(s_audio_service);
    audio_service_config_t audio = AUDIO_SERVICE_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, audio_service_create(&audio, &s_audio_service));
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    TEST_ASSERT_EQUAL(ESP_OK, audio_test_codec_create());
    audio_hub_config_t hub = AUDIO_HUB_DEFAULT_CONFIG();
    hub.mixer.sample_rate = hub.capture.sample_rate = AUDIO_TEST_CODEC_SAMPLE_RATE;
    hub.mixer.channels = hub.capture.channels = AUDIO_TEST_CODEC_CHANNELS;
    hub.mixer.bits = hub.capture.bits = AUDIO_TEST_CODEC_BITS;
#if CONFIG_AUDIO_TEST_BOARD_CODEC
    hub.mixer.output_volume = CONFIG_AUDIO_TEST_OUTPUT_VOLUME;
#endif
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_start(&hub));
#if CONFIG_AUDIO_TEST_DISPLAY
    TEST_ASSERT_EQUAL(ESP_OK, audio_test_ui_create());
#endif
#endif
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install, .task_stack_bytes = LUA_AUDIO_TASK_STACK_BYTES, .job_timeout_ms = AUDIO_TEST_JOB_TIMEOUT_MS};
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    if (s_hold_release) {
        xSemaphoreGive(s_hold_release);
    }
    // Lua handles hold hub tracks and subscribers, so the runtime goes before the hubs and the hubs before the codecs.
    esp_err_t err = claw_test_lua_end();
    if (err != ESP_OK) {
        TEST_FAIL_MESSAGE("live Lua jobs still borrow the audio and display services");
        return;
    }
    if (s_hold_entered) {
        vSemaphoreDelete(s_hold_entered); s_hold_entered = NULL;
    }
    if (s_hold_release) {
        vSemaphoreDelete(s_hold_release); s_hold_release = NULL;
    }
    if (s_hold_left) {
        vSemaphoreDelete(s_hold_left); s_hold_left = NULL;
    }
    esp_err_t service_err = audio_service_delete(s_audio_service);
    if (service_err == ESP_OK) {
        s_audio_service = NULL;
    }
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    esp_err_t hub_err = audio_hub_stop();
#if CONFIG_AUDIO_TEST_DISPLAY
    audio_test_ui_destroy();
#endif
    if (hub_err == ESP_OK) {
        audio_test_codec_destroy();
    }
    TEST_ASSERT_EQUAL(ESP_OK, hub_err);
#endif
    TEST_ASSERT_EQUAL(ESP_OK, service_err);
}

#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
#if CONFIG_AUDIO_TEST_DISPLAY
TEST_CASE("LCD color submission failure returns and permits a new session", "[audio][display_error]")
{
    claw_test_lua_expect_code(
        "local display = require('display'); local test = require('audio_test'); "
        "do local screen <close> = assert(display.open()); screen:beginFrame({clear='#102030'}); "
        "test.fail_display(); assert(screen:endFrame()); screen:beginFrame({clear='#304050'}); "
        "local ok, err = pcall(screen.endFrame, screen); assert(not ok and tostring(err):find('ESP_ERR_NO_MEM', 1, true)) end; "
        "do local screen <close> = assert(display.open()); screen:beginFrame({clear='#203040'}); "
        "assert(screen:endFrame()) end; return {display_recovered=true}",
        NULL, CLAW_LUA_JOB_DONE, "display_recovered");
}
#endif

TEST_CASE("audio shutdown retains borrowed services until a native call returns", "[audio][teardown]")
{
    s_hold_entered = xSemaphoreCreateBinary();
    s_hold_release = xSemaphoreCreateBinary();
    s_hold_left = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_hold_entered);
    TEST_ASSERT_NOT_NULL(s_hold_release);
    TEST_ASSERT_NOT_NULL(s_hold_left);
    claw_lua_runtime_handle_t runtime = claw_test_lua_runtime();
    claw_lua_job_id_t id;
    claw_test_lua_submit_code("local output <close> = assert(require('audio').open_output({sample_rate=16000,channels=1,bits=16})); require('audio_test').hold()", NULL, id);
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_hold_entered, pdMS_TO_TICKS(5000)));
    esp_err_t stopped = claw_test_lua_end();
    bool retained = claw_test_lua_runtime() == runtime;
    audio_mixer_handle_t mixer = NULL;
    size_t total = 0, used = 0;
    esp_err_t hub = audio_hub_get_mixer(&mixer);
    esp_err_t usage = hub == ESP_OK ? audio_mixer_get_app_track_usage(mixer, &total, &used) : hub;
    // Release the blocked call before asserting, including when shutdown failed unexpectedly.
    xSemaphoreGive(s_hold_release);
    BaseType_t left = xSemaphoreTake(s_hold_left, pdMS_TO_TICKS(5000));
    esp_err_t retried = claw_test_lua_end();
    size_t final_used = 0;
    esp_err_t final_usage = hub == ESP_OK ? audio_mixer_get_app_track_usage(mixer, &total, &final_used) : hub;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, stopped);
    TEST_ASSERT_TRUE(retained);
    TEST_ASSERT_EQUAL(ESP_OK, usage);
    TEST_ASSERT_EQUAL(1, used);
    TEST_ASSERT_EQUAL(pdTRUE, left);
    TEST_ASSERT_EQUAL(ESP_OK, retried);
    TEST_ASSERT_NULL(claw_test_lua_runtime());
    TEST_ASSERT_EQUAL(ESP_OK, final_usage);
    TEST_ASSERT_EQUAL(0, final_used);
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

TEST_CASE("audio output separates hardware volume and software gain and reaches the codec", "[audio]")
{
    expect_case("output_device");
}

TEST_CASE("audio input separates hardware and software gain and reads from the capture hub", "[audio]")
{
    expect_case("input_device");
}

TEST_CASE("audio player reserves an independent track until closed", "[audio]")
{
    expect_case("player_lifecycle");
}

TEST_CASE("audio input, meter and spectrum measure level and spectrum", "[audio][analysis]")
{
    expect_case("meter_spectrum");
}

TEST_CASE("audio writer records an exact-duration WAV file", "[audio][record]")
{
    expect_case("record_wav");
}

TEST_CASE("audio sampler mixes voices and owns its output", "[audio][sample]")
{
    claw_test_lua_expect_file("audio_sample_player.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio player stops a WAV early and replays it", "[audio][player]")
{
    claw_test_lua_expect_file("audio_play_stop_replay.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio input streams PCM into an IPC buffer and reports overruns", "[audio]")
{
    char args[AUDIO_TEST_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"seconds\":%d}", AUDIO_TEST_IPC_SECONDS) < (int)sizeof(args));
    claw_test_lua_expect_file("audio_ipc_pcm.lua", args, CLAW_LUA_JOB_DONE, "slow_consumer_dropped_bytes");
}

TEST_CASE("audio_spectrum example reads level and spectrum", "[audio][example]")
{
    claw_test_lua_expect_file("audio_spectrum.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio_device_tone example plays tones", "[audio][example][tone]")
{
    claw_test_lua_expect_file("audio_device_tone.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio_record_play_aac example records and plays back AAC", "[audio][example][record]")
{
    claw_test_lua_expect_file("audio_record_play_aac.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("audio PCM endpoints compose formats, gains, waits and scoped ownership", "[audio][pcm]")
{
    claw_test_lua_expect_file("audio_pcm.lua", NULL, CLAW_LUA_JOB_DONE, "pcm_endpoints_complete");
}

TEST_CASE("audio production pipeline composes decoder, spectrum and output without underrun", "[audio][production]")
{
    claw_test_lua_expect_file("audio_production.lua", NULL, CLAW_LUA_JOB_DONE, "\"complete\":true");
}

#endif

TEST_CASE("audio analysis calibrates independent windows without acquiring hardware", "[audio][analysis][software]")
{
    claw_test_lua_expect_file("audio_analysis.lua", NULL, CLAW_LUA_JOB_DONE, "analysis_complete");
}

TEST_CASE("audio decoder preserves final PCM and closes under source backpressure", "[audio][decode][software]")
{
    claw_test_lua_expect_file("audio_decode.lua", NULL, CLAW_LUA_JOB_DONE, "decoder_complete");
}

TEST_CASE("audio stream decoders preserve packet consumption, small destinations and truncated tails", "[audio][stream_decode][software]")
{
    claw_test_lua_expect_file("audio_stream_decode.lua", NULL, CLAW_LUA_JOB_DONE, "stream_decode_complete");
}

TEST_CASE("audio Opus decoder covers rates, channels and packet durations with conversion", "[audio][stream_decode][stream_matrix][software]")
{
    claw_test_lua_expect_file("audio_stream_decode.lua", "{\"matrix\":\"opus\"}", CLAW_LUA_JOB_DONE, "stream_decode_matrix_complete");
}

TEST_CASE("audio AAC decoder covers rates and channels with conversion", "[audio][stream_decode][stream_matrix][software]")
{
    claw_test_lua_expect_file("audio_stream_decode.lua", "{\"matrix\":\"aac\"}", CLAW_LUA_JOB_DONE, "stream_decode_matrix_complete");
}

TEST_CASE("audio software APIs register independently of codec hardware", "[audio][software]")
{
    claw_test_lua_expect_file("audio_software.lua", NULL, CLAW_LUA_JOB_DONE, "software_complete");
}

TEST_CASE("audio admission owner enforces capacity and survives a busy delete", "[audio][service]")
{
    audio_service_handle_t owner = NULL;
    audio_service_config_t cfg = {.max_instances = 2};
    esp_err_t created = audio_service_create(&cfg, &owner);
    TEST_ASSERT_EQUAL(ESP_OK, created);
    audio_service_handle_t rejected = owner;
    audio_service_config_t invalid = {.max_instances = 0};
    esp_err_t invalid_result = audio_service_create(&invalid, &rejected);
    bool cleared = rejected == NULL;
    esp_err_t first = audio_service_acquire(owner);
    esp_err_t second = audio_service_acquire(owner);
    esp_err_t third = audio_service_acquire(owner);
    esp_err_t busy = audio_service_delete(owner);
    size_t total = 0, used = 0;
    esp_err_t usage = audio_service_get_usage(owner, &total, &used);
    if (first == ESP_OK) {
        audio_service_release(owner);
    }
    if (second == ESP_OK) {
        audio_service_release(owner);
    }
    if (third == ESP_OK) {
        audio_service_release(owner);
    }
    esp_err_t deleted = audio_service_delete(owner); owner = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, invalid_result); TEST_ASSERT_TRUE(cleared);
    TEST_ASSERT_EQUAL(ESP_OK, first); TEST_ASSERT_EQUAL(ESP_OK, second);
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, third); TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, busy);
    TEST_ASSERT_EQUAL(ESP_OK, usage); TEST_ASSERT_EQUAL(2, total); TEST_ASSERT_EQUAL(2, used);
    TEST_ASSERT_EQUAL(ESP_OK, deleted);
}

TEST_CASE("audio stream encoders preserve framing, padding, reset and application slicing", "[audio][encoding][software]")
{
    claw_test_lua_expect_file("audio_encoding.lua", NULL, CLAW_LUA_JOB_DONE, "encoding_complete");
}

TEST_CASE("audio file encoders finish containers and preserve PCM and packet boundaries", "[audio][files][software]")
{
    claw_test_lua_expect_file("audio_files.lua", NULL, CLAW_LUA_JOB_DONE, "files_complete");
}

TEST_CASE("audio Opus encoder supports the complete rate, channel and frame-duration matrix", "[audio][encoding][opus_matrix][software]")
{
    claw_test_lua_expect_file("audio_encoding.lua", "{\"matrix\":\"opus\"}", CLAW_LUA_JOB_DONE, "encoding_matrix_complete");
}

TEST_CASE("audio AAC encoder supports the complete rate and channel matrix", "[audio][encoding][aac_matrix][software]")
{
    claw_test_lua_expect_file("audio_encoding.lua", "{\"matrix\":\"aac\"}", CLAW_LUA_JOB_DONE, "encoding_matrix_complete");
}

TEST_CASE("audio native and Lua allocation failures release owners and allow reopening", "[audio][allocation][software]")
{
    claw_test_lua_expect_file("audio_software.lua", "{\"allocations\":true}", CLAW_LUA_JOB_DONE, "allocation_complete");
}
