/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_encoder.h"
#include "claw_test_lua.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "unity.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define FILE_TEST_PCM_BYTES 640
#define FILE_TEST_HEADER_BYTES 44
#define FILE_TEST_SHORT_BYTES 3
#define FILE_TEST_PATH_BYTES 96
#define CODEC_TEST_SMALL_STACK_BYTES 8192

typedef enum { FILE_FAULT_NONE, FILE_FAULT_SHORT, FILE_FAULT_WRITE, FILE_FAULT_SEEK, FILE_FAULT_FLUSH, FILE_FAULT_CLOSE, FILE_FAULT_HEADER } file_fault_t;

/* The serial Unity case owns one WAV file; all unrelated stdio remains untouched. */
static _Atomic(FILE *) s_file;
static _Atomic int s_fault;
static _Atomic bool s_capture_file;
static _Atomic bool s_applied;

size_t __real_fwrite(const void *data, size_t size, size_t count, FILE *file);
int __real_fseek(FILE *file, long offset, int origin);
int __real_fflush(FILE *file);
int __real_fclose(FILE *file);

static bool file_take_fault(FILE *file, file_fault_t fault)
{
    if (!file || file != atomic_load(&s_file)) {
        return false;
    }
    int expected = fault;
    if (!atomic_compare_exchange_strong(&s_fault, &expected, FILE_FAULT_NONE)) {
        return false;
    }
    s_applied = true;
    return true;
}

size_t __wrap_fwrite(const void *data, size_t size, size_t count, FILE *file)
{
    if (size == 1 && count == FILE_TEST_HEADER_BYTES && !memcmp(data, "RIFF", 4) && atomic_exchange(&s_capture_file, false)) {
        atomic_store(&s_file, file);
        if (file_take_fault(file, FILE_FAULT_HEADER)) {
            return 0;
        }
        return __real_fwrite(data, size, count, file);
    }
    if (size == 1 && file_take_fault(file, FILE_FAULT_WRITE)) {
        return 0;
    }
    if (size == 1 && count > FILE_TEST_SHORT_BYTES && file_take_fault(file, FILE_FAULT_SHORT)) {
        count = FILE_TEST_SHORT_BYTES;
    }
    return __real_fwrite(data, size, count, file);
}

int __wrap_fseek(FILE *file, long offset, int origin)
{
    return file_take_fault(file, FILE_FAULT_SEEK) ? -1 : __real_fseek(file, offset, origin);
}

int __wrap_fflush(FILE *file)
{
    int result = __real_fflush(file);
    return file_take_fault(file, FILE_FAULT_FLUSH) ? EOF : result;
}

int __wrap_fclose(FILE *file)
{
    bool fail = file_take_fault(file, FILE_FAULT_CLOSE);
    FILE *expected = file;
    atomic_compare_exchange_strong(&s_file, &expected, NULL);
    int result = __real_fclose(file);
    return fail ? EOF : result;
}

TEST_CASE("audio file encoder resumes short writes and reports header, flush and close failures", "[audio][files][file_error]")
{
    int16_t pcm[FILE_TEST_PCM_BYTES / sizeof(int16_t)];
    for (size_t i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i) {
        pcm[i] = i;
    }
    audio_encoding_config_t cfg = {.kind = AUDIO_ENCODING_WAV, .input = {.sample_rate = 16000, .channels = 1, .bits = 16, .bytes_per_frame = 2}};
    cfg.output = cfg.input;
    for (file_fault_t fault = FILE_FAULT_SHORT; fault <= FILE_FAULT_HEADER; ++fault) {
        char path[FILE_TEST_PATH_BYTES];
        claw_test_lua_path("file-fault.wav", path, sizeof(path));
        s_fault = fault; s_applied = false; s_capture_file = true;
        audio_file_encoder_handle_t encoder = NULL;
        esp_err_t created = audio_file_encoder_create(path, &cfg, &encoder);
        esp_err_t written = encoder ? audio_file_encoder_write(encoder, pcm, sizeof(pcm)) : ESP_ERR_INVALID_STATE;
        esp_err_t finished = encoder ? audio_file_encoder_finish(encoder) : ESP_ERR_INVALID_STATE;
        esp_err_t repeated = encoder ? audio_file_encoder_finish(encoder) : ESP_ERR_INVALID_STATE;
        audio_file_encoder_delete(encoder); encoder = NULL;
        bool applied = s_applied;
        bool closed = atomic_exchange(&s_file, NULL) == NULL;
        s_capture_file = false; s_fault = FILE_FAULT_NONE;
        uint8_t file_data[FILE_TEST_HEADER_BYTES + FILE_TEST_PCM_BYTES];
        FILE *file = fopen(path, "rb");
        size_t bytes = file ? fread(file_data, 1, sizeof(file_data), file) : 0;
        if (file) {
            fclose(file);
            file = NULL;
        }
        remove(path);
        TEST_ASSERT_TRUE(applied);
        TEST_ASSERT_TRUE(closed);
        TEST_ASSERT_EQUAL(fault == FILE_FAULT_HEADER ? ESP_FAIL : ESP_OK, created);
        if (fault != FILE_FAULT_HEADER) {
            TEST_ASSERT_EQUAL(fault == FILE_FAULT_WRITE ? ESP_FAIL : ESP_OK, written);
            TEST_ASSERT_EQUAL(fault == FILE_FAULT_SHORT ? ESP_OK : fault == FILE_FAULT_WRITE ? ESP_ERR_INVALID_STATE : ESP_FAIL, finished);
            TEST_ASSERT_EQUAL(fault == FILE_FAULT_SHORT ? ESP_OK : ESP_ERR_INVALID_STATE, repeated);
        }
        if (fault == FILE_FAULT_SHORT) {
            TEST_ASSERT_EQUAL(sizeof(file_data), bytes);
            TEST_ASSERT_EQUAL_MEMORY(pcm, file_data + FILE_TEST_HEADER_BYTES, sizeof(pcm));
            uint32_t payload = file_data[40] | (uint32_t)file_data[41] << 8 | (uint32_t)file_data[42] << 16 | (uint32_t)file_data[43] << 24;
            TEST_ASSERT_EQUAL(sizeof(pcm), payload);
        }
    }
}

#if CONFIG_AUDIO_ENCODER_AAC_SUPPORT
typedef struct {
    SemaphoreHandle_t done;
    esp_err_t result;
} stack_probe_t;

static void codec_small_stack_task(void *ctx)
{
    stack_probe_t *probe = ctx;
    audio_encoding_config_t cfg = {.kind = AUDIO_ENCODING_AAC, .input = {.sample_rate = 16000, .channels = 1, .bits = 16, .bytes_per_frame = 2}};
    cfg.output = cfg.input;
    audio_encoding_handle_t encoder = NULL;
    probe->result = audio_encoding_create(&cfg, &encoder);
    audio_encoding_delete(encoder); encoder = NULL;
    xSemaphoreGive(probe->done);
    vTaskDelete(NULL);
}

TEST_CASE("audio codec rejects an undersized caller stack before entering the dependency", "[audio][encoding][stack]")
{
    stack_probe_t probe = {.done = xSemaphoreCreateBinary(), .result = ESP_OK};
    TEST_ASSERT_NOT_NULL(probe.done);
    bool created = xTaskCreate(codec_small_stack_task, "codec-stack-test", CODEC_TEST_SMALL_STACK_BYTES, &probe, 5, NULL) == pdPASS;
    if (created) {
        xSemaphoreTake(probe.done, portMAX_DELAY);
    }
    vSemaphoreDelete(probe.done); probe.done = NULL;
    TEST_ASSERT_TRUE(created);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, probe.result);
}
#endif
