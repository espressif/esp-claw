/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/cdefs.h>
#include <sys/stat.h>

#include "audio_codec_data_if.h"
#include "audio_codec_if.h"
#include "audio_hub.h"
#include "dev_audio_codec.h"
#include "claw_paths.h"
#include "lua_module_storage.h"
#include "lauxlib.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include "claw_lua_module.h"
#include <stdlib.h>
#include "esp_codec_dev.h"
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "lua_module_audio.h"
#include "unity.h"
#include "unity_test_runner.h"
#include "wear_levelling.h"

#define TEST_FATFS_BASE_PATH       "/fatfs"
#define TEST_FATFS_PARTITION_LABEL "storage"
#define TEST_LUA_BASE_DIR          TEST_FATFS_BASE_PATH "/scripts"
#define TEST_AUDIO_DIR             TEST_FATFS_BASE_PATH "/audio_test"
#define TEST_HARNESS_PATH          TEST_AUDIO_DIR "/harness.lua"
#define TEST_OUTPUT_SIZE           4096
#define TEST_MOCK_RATE             48000
#define TEST_MOCK_CHANNELS         2
#define TEST_MOCK_BITS             16
#define TEST_OUTPUT_WAIT_MS        500

static const char *TEST_TAG = "audio_test_app";
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static claw_lua_runtime_handle_t s_runtime;
static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t client);
esp_err_t __wrap_esp_http_client_perform(esp_http_client_handle_t client);
static void *s_http_reuse_wrap_refs[] __attribute__((used)) = {
    __wrap_esp_http_client_init,
    __wrap_esp_http_client_cleanup,
    __wrap_esp_http_client_perform,
};

extern const uint8_t lua_harness_lua_start[] asm("_binary_harness_lua_start");
extern const uint8_t lua_harness_lua_end[] asm("_binary_harness_lua_end");

typedef struct {
    audio_codec_if_t base;
    esp_codec_dev_sample_info_t fs;
    bool opened;
    bool enabled;
    bool muted;
    bool mic_muted;
    float vol_db;
    float mic_gain_db;
} test_codec_if_t;

typedef struct {
    audio_codec_data_if_t base;
    esp_codec_dev_sample_info_t fs;
    bool opened;
    bool enabled;
    _Atomic uint32_t read_idx;
    _Atomic uint32_t read_bytes;
    _Atomic uint32_t write_bytes;
} test_data_if_t;

typedef struct {
    test_codec_if_t codec;
    test_data_if_t data;
    esp_codec_dev_handle_t dev;
} test_codec_dev_t;

static test_codec_dev_t s_output_codec;
static test_codec_dev_t s_input_codec;

static esp_err_t ensure_dir(const char *path)
{
    struct stat st;

    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    if (mkdir(path, 0775) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
    ESP_LOGE(TEST_TAG, "mkdir failed: path=%s errno=%d", path, errno);
    return ESP_FAIL;
}

static esp_err_t write_harness(void)
{
    FILE *file;
    size_t size;

    size = (size_t)(lua_harness_lua_end - lua_harness_lua_start);
    if (size > 0 && lua_harness_lua_start[size - 1] == '\0') {
        size--;
    }

    file = fopen(TEST_HARNESS_PATH, "wb");
    if (!file) {
        ESP_LOGE(TEST_TAG, "open failed: path=%s errno=%d", TEST_HARNESS_PATH, errno);
        return ESP_FAIL;
    }
    size_t written = fwrite(lua_harness_lua_start, 1, size, file);
    if (written != size) {
        fclose(file);
        ESP_LOGE(TEST_TAG, "write failed: path=%s written=%u size=%u errno=%d", TEST_HARNESS_PATH, (unsigned)written, (unsigned)size, errno);
        return ESP_FAIL;
    }
    if (fclose(file) != 0) {
        ESP_LOGE(TEST_TAG, "close failed: path=%s errno=%d", TEST_HARNESS_PATH, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t prepare_lua_scripts(void)
{
    esp_err_t err = ensure_dir(TEST_LUA_BASE_DIR);
    if (err != ESP_OK) {
        return err;
    }
    err = ensure_dir(TEST_AUDIO_DIR);
    if (err != ESP_OK) {
        return err;
    }
    return write_harness();
}

static esp_err_t init_fatfs(void)
{
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 12,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    esp_err_t err;

    err = esp_vfs_fat_spiflash_mount_rw_wl(TEST_FATFS_BASE_PATH, TEST_FATFS_PARTITION_LABEL, &mount_config, &s_wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TEST_TAG, "mount FATFS failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_vfs_fat_spiflash_format_cfg_rw_wl(TEST_FATFS_BASE_PATH, TEST_FATFS_PARTITION_LABEL, &mount_config);
    if (err != ESP_OK) {
        ESP_LOGE(TEST_TAG, "format FATFS failed: %s", esp_err_to_name(err));
    }
    return err;
}

static int test_data_open(const audio_codec_data_if_t *h, void *data_cfg, int cfg_size)
{
    test_data_if_t *data = (test_data_if_t *)h;

    (void)data_cfg;
    (void)cfg_size;
    data->opened = true;
    return ESP_CODEC_DEV_OK;
}

static bool test_data_is_open(const audio_codec_data_if_t *h)
{
    return ((const test_data_if_t *)h)->opened;
}

static int test_data_enable(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type, bool enable)
{
    test_data_if_t *data = (test_data_if_t *)h;

    (void)dev_type;
    data->enabled = enable;
    return ESP_CODEC_DEV_OK;
}

static int test_data_set_fmt(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type, esp_codec_dev_sample_info_t *fs)
{
    test_data_if_t *data = (test_data_if_t *)h;

    (void)dev_type;
    data->fs = *fs;
    return ESP_CODEC_DEV_OK;
}

static int test_data_read(const audio_codec_data_if_t *h, uint8_t *data_buf, int size)
{
    test_data_if_t *data = (test_data_if_t *)h;

    if (!data || !data_buf || size < 0) {
        ESP_LOGE(TEST_TAG, "mock read invalid arg");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    for (int i = 0; i < size; i++) {
        data_buf[i] = (uint8_t)((data->read_idx + (uint32_t)i) & 0xFF);
    }
    data->read_idx += (uint32_t)size;
    data->read_bytes += (uint32_t)size;
    return ESP_CODEC_DEV_OK;
}

static int test_data_write(const audio_codec_data_if_t *h, uint8_t *data_buf, int size)
{
    test_data_if_t *data = (test_data_if_t *)h;

    if (!data || !data_buf || size < 0) {
        ESP_LOGE(TEST_TAG, "mock write invalid arg");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    data->write_bytes += (uint32_t)size;
    return ESP_CODEC_DEV_OK;
}

static int test_data_close(const audio_codec_data_if_t *h)
{
    test_data_if_t *data = (test_data_if_t *)h;

    data->opened = false;
    data->enabled = false;
    return ESP_CODEC_DEV_OK;
}

static test_codec_if_t *codec_from_base(const audio_hw_base_t *h)
{
    return __containerof(h, test_codec_if_t, base.hw_base);
}

static int test_codec_open(const audio_hw_base_t *h, void *cfg, int cfg_size)
{
    test_codec_if_t *codec = codec_from_base(h);

    (void)cfg;
    (void)cfg_size;
    codec->opened = true;
    return ESP_CODEC_DEV_OK;
}

static bool test_codec_is_open(const audio_hw_base_t *h)
{
    return codec_from_base(h)->opened;
}

static int test_codec_enable(const audio_codec_if_t *h, bool enable)
{
    test_codec_if_t *codec = (test_codec_if_t *)h;

    codec->enabled = enable;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_set_fs(const audio_hw_base_t *h, esp_codec_dev_sample_info_t *fs, esp_codec_dev_type_t type)
{
    test_codec_if_t *codec = codec_from_base(h);

    (void)type;
    codec->fs = *fs;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_mute(const audio_codec_if_t *h, int ch_mask, bool mute)
{
    test_codec_if_t *codec = (test_codec_if_t *)h;

    (void)ch_mask;
    codec->muted = mute;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_set_vol(const audio_codec_if_t *h, int ch_mask, float db)
{
    test_codec_if_t *codec = (test_codec_if_t *)h;

    (void)ch_mask;
    codec->vol_db = db;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_set_mic_gain(const audio_codec_if_t *h, int ch_mask, float db)
{
    test_codec_if_t *codec = (test_codec_if_t *)h;

    (void)ch_mask;
    codec->mic_gain_db = db;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_mute_mic(const audio_codec_if_t *h, int ch_mask, bool mute)
{
    test_codec_if_t *codec = (test_codec_if_t *)h;

    (void)ch_mask;
    codec->mic_muted = mute;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_get_reg(const audio_hw_base_t *h, int reg, int *value)
{
    (void)h;

    if (!value) {
        ESP_LOGE(TEST_TAG, "mock get_reg invalid value pointer");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    (void)reg;
    return ESP_CODEC_DEV_NOT_SUPPORT;
}

static int test_codec_close(const audio_hw_base_t *h)
{
    test_codec_if_t *codec = codec_from_base(h);

    codec->opened = false;
    codec->enabled = false;
    return ESP_CODEC_DEV_OK;
}

static const audio_hw_adc_if_t s_test_adc_if = {
    .ops = {
        .enable = test_codec_enable,
        .mute = test_codec_mute_mic,
        .set_vol = test_codec_set_mic_gain,
    },
};

static const audio_hw_dac_if_t s_test_dac_if = {
    .ops = {
        .enable = test_codec_enable,
        .mute = test_codec_mute,
        .set_vol = test_codec_set_vol,
    },
};

static void init_mock_ifaces(test_codec_dev_t *mock)
{
    memset(mock, 0, sizeof(*mock));
    mock->codec.base.hw_base.open = test_codec_open;
    mock->codec.base.hw_base.is_open = test_codec_is_open;
    mock->codec.base.hw_base.set_fs = test_codec_set_fs;
    mock->codec.base.hw_base.get_reg = test_codec_get_reg;
    mock->codec.base.hw_base.close = test_codec_close;
    mock->codec.base.adc_if = &s_test_adc_if;
    mock->codec.base.dac_if = &s_test_dac_if;
    mock->data.base.open = test_data_open;
    mock->data.base.is_open = test_data_is_open;
    mock->data.base.enable = test_data_enable;
    mock->data.base.set_fmt = test_data_set_fmt;
    mock->data.base.read = test_data_read;
    mock->data.base.write = test_data_write;
    mock->data.base.close = test_data_close;
    mock->codec.base.hw_base.open(&mock->codec.base.hw_base, NULL, 0);
    mock->data.base.open(&mock->data.base, NULL, 0);
}

static esp_err_t init_mock_codecs(void)
{
    esp_codec_dev_cfg_t output_cfg;
    esp_codec_dev_cfg_t input_cfg;

    init_mock_ifaces(&s_output_codec);
    init_mock_ifaces(&s_input_codec);

    output_cfg = (esp_codec_dev_cfg_t) {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = &s_output_codec.codec.base,
        .data_if = &s_output_codec.data.base,
    };
    input_cfg = (esp_codec_dev_cfg_t) {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = &s_input_codec.codec.base,
        .data_if = &s_input_codec.data.base,
    };

    s_output_codec.dev = esp_codec_dev_new(&output_cfg);
    s_input_codec.dev = esp_codec_dev_new(&input_cfg);
    if (!s_output_codec.dev || !s_input_codec.dev) {
        ESP_LOGE(TEST_TAG, "mock codec device create failed");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// The production audio hubs resolve board devices; tests provide only that seam.
esp_err_t __wrap_esp_board_manager_get_device_handle(const char *name, void **out)
{
    static dev_audio_codec_handles_t output, input;
    if (!name || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    output.codec_dev = s_output_codec.dev;
    input.codec_dev = s_input_codec.dev;
    if (!strcmp(name, "audio_dac")) {
        *out = &output;
    } else if (!strcmp(name, "audio_adc")) {
        *out = &input;
    } else {
        *out = NULL;
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

static void reset_mock_stats(void)
{
    s_output_codec.data.read_idx = 0;
    s_output_codec.data.read_bytes = 0;
    s_output_codec.data.write_bytes = 0;
    s_input_codec.data.read_idx = 0;
    s_input_codec.data.read_bytes = 0;
    s_input_codec.data.write_bytes = 0;
}

static int lua_audio_test_reset_stats(lua_State *L)
{
    reset_mock_stats();
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_audio_test_stats(lua_State *L)
{
    lua_newtable(L);
    lua_pushinteger(L, s_output_codec.data.write_bytes);
    lua_setfield(L, -2, "output_write_bytes");
    lua_pushinteger(L, s_input_codec.data.read_bytes);
    lua_setfield(L, -2, "input_read_bytes");
    return 1;
}

static int lua_audio_test_wait_output(lua_State *L)
{
    lua_Integer minimum = luaL_checkinteger(L, 1);
    luaL_argcheck(L, minimum > 0, 1, "expected positive byte count");
    TickType_t start = xTaskGetTickCount();
    while (atomic_load(&s_output_codec.data.write_bytes) < (uint32_t)minimum &&
            xTaskGetTickCount() - start < pdMS_TO_TICKS(TEST_OUTPUT_WAIT_MS) &&
            !claw_lua_runtime_stop_requested(L)) {
        vTaskDelay(1);
    }
    lua_pushboolean(L, atomic_load(&s_output_codec.data.write_bytes) >= (uint32_t)minimum);
    return 1;
}

static int luaopen_audio_test(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"reset_stats",  lua_audio_test_reset_stats},
        {"stats",        lua_audio_test_stats},
        {"wait_output",  lua_audio_test_wait_output},
        {NULL, NULL},
    };

    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    return 1;
}

static esp_err_t init_lua_runtime(void)
{
    static const claw_lua_runtime_config_t config = {
        .max_jobs = 16, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = 10000, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = TEST_FATFS_BASE_PATH, .results_dir = TEST_FATFS_BASE_PATH "/lua_results",
    };
    esp_err_t err = claw_lua_runtime_create(&config, &s_runtime);
    if (err != ESP_OK) {
        return err;
    }
    err = lua_module_audio_register(s_runtime);
    if (err == ESP_OK) {
        err = lua_module_storage_register(s_runtime, NULL);
    }
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(s_runtime, "audio_test", luaopen_audio_test, NULL, NULL);
    }
    return err == ESP_OK ? claw_lua_runtime_start(s_runtime) : err;
}

static void run_lua_case(const char *case_name, uint32_t timeout_ms, const char *expected)
{
    char *args_json = NULL;
    TEST_ASSERT_TRUE(asprintf(&args_json, "{\"case\":\"%s\",\"base\":\"%s\"}", case_name, TEST_AUDIO_DIR) > 0);
    claw_lua_request_t request = {.path = TEST_HARNESS_PATH, .args_json = args_json, .timeout_ms = timeout_ms, .timeout_set = true};
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_submit(s_runtime, &request, &s_context, id);
    free(args_json);
    TEST_ASSERT_EQUAL(ESP_OK, err);
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, id, &s_context, timeout_ms + 1000, &snapshot));
    printf("Lua case '%s': %s\n", case_name, snapshot.json);
    claw_lua_job_status_t status = snapshot.status;
    claw_lua_runtime_snapshot_free(&snapshot);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, status);
    char *tail = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_tail(s_runtime, id, &s_context, 0, TEST_OUTPUT_SIZE, &tail));
    bool matched = !expected || strstr(tail, expected) != NULL;
    printf("%s\n", tail);
    claw_lua_runtime_buffer_free(tail);
    TEST_ASSERT_TRUE(matched);
}

void setUp(void)
{
    reset_mock_stats();
}

void tearDown(void)
{
    reset_mock_stats();
}

TEST_CASE("audio functional: require module exposes object APIs", "[audio][functional]")
{
    run_lua_case("api", 5000, "api ok");
}

TEST_CASE("audio error: invalid device arguments return clear errors", "[audio][error]")
{
    run_lua_case("invalid_args", 5000, "invalid_args ok");
}

TEST_CASE("audio output: open info volume mute write and tone", "[audio][output]")
{
    run_lua_case("output_device", 10000, "output_device ok");
}

TEST_CASE("audio input: open info volume and read", "[audio][input]")
{
    run_lua_case("input_device", 5000, "input_device ok");
}

TEST_CASE("audio player: object lifecycle keeps output busy", "[audio][player]")
{
    run_lua_case("player_lifecycle", 5000, "player_lifecycle ok");
}

TEST_CASE("audio analyzer: level and spectrum reads", "[audio][analyzer]")
{
    run_lua_case("analyzer", 10000, "analyzer ok");
}

TEST_CASE("audio recorder: write WAV from input stream", "[audio][recorder]")
{
    run_lua_case("recorder_wav", 10000, "recorder_wav ok");
}

void app_main(void)
{
    ESP_ERROR_CHECK(init_fatfs());
    ESP_ERROR_CHECK(prepare_lua_scripts());
    ESP_ERROR_CHECK(init_mock_codecs());
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_SYSTEM, "/system"));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_DATA, TEST_FATFS_BASE_PATH));
    audio_hub_config_t hub = AUDIO_HUB_DEFAULT_CONFIG();
    hub.mixer.sample_rate = TEST_MOCK_RATE;
    hub.mixer.channels = TEST_MOCK_CHANNELS;
    hub.mixer.bits = TEST_MOCK_BITS;
    hub.capture.sample_rate = TEST_MOCK_RATE;
    hub.capture.channels = TEST_MOCK_CHANNELS;
    hub.capture.bits = TEST_MOCK_BITS;
    ESP_ERROR_CHECK(audio_hub_start(&hub));
    ESP_ERROR_CHECK(init_lua_runtime());
    unity_run_menu();
}
