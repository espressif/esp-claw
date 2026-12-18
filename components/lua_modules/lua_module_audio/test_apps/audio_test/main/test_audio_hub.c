/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "audio_capture.h"
#include "audio_core.h"
#include "audio_hub.h"
#include "audio_mixer.h"
#include "audio_test_codec.h"
#include "esp_ae_mixer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "unity.h"

#define MIX_TEST_FRAMES 32

TEST_CASE("audio mixer saturates positive and negative full-scale sources", "[audio][hub]")
{
    esp_ae_mixer_info_t sources[2] = {
        {.weight1 = 1, .weight2 = 1, .transit_time = 1},
        {.weight1 = 1, .weight2 = 1, .transit_time = 1},
    };
    for (int bits = 16; bits <= 32; bits += 16) {
        esp_ae_mixer_cfg_t config = {.sample_rate = 48000, .channel = 1, .bits_per_sample = bits, .src_num = 2, .src_info = sources};
        esp_ae_mixer_handle_t mixer = NULL;
        TEST_ASSERT_EQUAL(ESP_AE_ERR_OK, esp_ae_mixer_open(&config, &mixer));
        _Alignas(16) int32_t input32[MIX_TEST_FRAMES], output32[MIX_TEST_FRAMES];
        _Alignas(16) int16_t input16[MIX_TEST_FRAMES], output16[MIX_TEST_FRAMES];
        esp_ae_sample_t input[] = {bits == 16 ? (void *)input16 : (void *)input32, bits == 16 ? (void *)input16 : (void *)input32};
        int positive_error = 0, negative_error = 0;
        for (int sign = 1; sign >= -1; sign -= 2) {
            for (int i = 0; i < MIX_TEST_FRAMES; ++i) {
                input16[i] = sign > 0 ? INT16_MAX : INT16_MIN;
                input32[i] = sign > 0 ? INT32_MAX : INT32_MIN;
            }
            esp_ae_err_t err = ESP_AE_ERR_OK;
            for (int warmup = 0; warmup < 4; ++warmup) {
                err = esp_ae_mixer_process(mixer, MIX_TEST_FRAMES, input, bits == 16 ? (void *)output16 : (void *)output32);
            }
            int failed = err != ESP_AE_ERR_OK;
            for (int i = 0; i < MIX_TEST_FRAMES; ++i) {
                int32_t value = bits == 16 ? output16[i] : output32[i];
                failed |= sign > 0 ? value < (bits == 16 ? INT16_MAX - 1 : INT32_MAX - 256) : value > (bits == 16 ? INT16_MIN + 1 : INT32_MIN + 256);
            }
            if (sign > 0) {
                positive_error = failed;
            } else {
                negative_error = failed;
            }
        }
        esp_ae_mixer_close(mixer);
        mixer = NULL;
        TEST_ASSERT_EQUAL_MESSAGE(0, positive_error, "positive full-scale sum did not saturate");
        TEST_ASSERT_EQUAL_MESSAGE(0, negative_error, "negative full-scale sum did not saturate");
    }
}

TEST_CASE("audio application track pool is independent of the system role", "[audio][hub]")
{
    audio_mixer_handle_t mixer = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_get_mixer(&mixer));
    audio_mixer_track_handle_t tracks[CONFIG_AUDIO_MIXER_APP_TRACK_NUM + 1] = {0};
    audio_mixer_track_handle_t extra = NULL;
    esp_err_t result = ESP_OK;
    size_t total = 0, used = 0;
    for (size_t i = 0; i < CONFIG_AUDIO_MIXER_APP_TRACK_NUM + 1; ++i) {
        result = audio_mixer_open_track(mixer, i == 0 ? AUDIO_MIXER_TRACK_SYSTEM : AUDIO_MIXER_TRACK_APP, "hub-test", &tracks[i]);
        if (result != ESP_OK) {
            break;
        }
        result = audio_mixer_track_set_gain(tracks[i], 0.5f);
        if (result != ESP_OK) {
            break;
        }
        int16_t samples[32] = {0};
        if (audio_mixer_track_try_write(tracks[i], samples, sizeof(samples)) != sizeof(samples)) {
            result = ESP_FAIL;
            break;
        }
    }
    esp_err_t full = audio_mixer_open_track(mixer, AUDIO_MIXER_TRACK_APP, "overflow", &extra);
    if (extra) {
        audio_mixer_close_track(extra);
        extra = NULL;
    }
    audio_mixer_get_app_track_usage(mixer, &total, &used);
    for (size_t i = 0; i < CONFIG_AUDIO_MIXER_APP_TRACK_NUM + 1; ++i) {
        if (tracks[i]) {
            esp_err_t drained = audio_mixer_track_flush(tracks[i]);
            if (result == ESP_OK) {
                result = drained;
            }
            audio_mixer_close_track(tracks[i]);
            tracks[i] = NULL;
        }
    }
    TEST_ASSERT_EQUAL(ESP_OK, result);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, full);
    TEST_ASSERT_EQUAL(CONFIG_AUDIO_MIXER_APP_TRACK_NUM, total);
    TEST_ASSERT_EQUAL(total, used);
    TEST_ASSERT_EQUAL(ESP_OK, audio_mixer_get_app_track_usage(mixer, &total, &used));
    TEST_ASSERT_EQUAL(0, used);
}

TEST_CASE("audio capture subscribers can close and reopen without retaining slots", "[audio][hub]")
{
    audio_capture_handle_t capture = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_get_capture(&capture));
    esp_err_t result = ESP_OK, full = ESP_OK;
    size_t total = 0, used = 0;
    for (size_t round = 0; round < 3; ++round) {
        audio_capture_sub_handle_t subs[CONFIG_AUDIO_CAPTURE_APP_SUB_NUM + 1] = {0}, extra = NULL;
        for (size_t i = 0; i < CONFIG_AUDIO_CAPTURE_APP_SUB_NUM + 1; ++i) {
            audio_capture_sub_format_t format = {.sample_rate = i % 2 ? 16000 : 48000, .channels = 1, .bits = 16, .ring_frames = 2};
            result = audio_capture_open_subscriber(capture, i == 0 ? AUDIO_CAPTURE_SUB_SYSTEM : AUDIO_CAPTURE_SUB_APP, &format, "hub-test", &subs[i]);
            if (result != ESP_OK) {
                break;
            }
        }
        full = audio_capture_open_subscriber(capture, AUDIO_CAPTURE_SUB_APP, NULL, "overflow", &extra);
        if (extra) {
            audio_capture_close_subscriber(extra);
            extra = NULL;
        }
        audio_capture_get_app_sub_usage(capture, &total, &used);
        for (size_t i = 0; i < CONFIG_AUDIO_CAPTURE_APP_SUB_NUM + 1; ++i) {
            if (subs[i]) {
                int16_t pcm[32];
                if (!audio_capture_sub_read(subs[i], pcm, sizeof(pcm), 1000)) {
                    result = ESP_FAIL;
                }
                esp_err_t closed = audio_capture_close_subscriber(subs[i]);
                if (result == ESP_OK) {
                    result = closed;
                }
                subs[i] = NULL;
            }
        }
        if (result != ESP_OK || full != ESP_ERR_INVALID_STATE || used != total) {
            break;
        }
    }
    TEST_ASSERT_EQUAL(ESP_OK, result);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, full);
    TEST_ASSERT_EQUAL(CONFIG_AUDIO_CAPTURE_APP_SUB_NUM, total);
    TEST_ASSERT_EQUAL(total, used);
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_get_app_sub_usage(capture, &total, &used));
    TEST_ASSERT_EQUAL(0, used);
}

typedef struct {
    SemaphoreHandle_t entered;
    SemaphoreHandle_t release;
    SemaphoreHandle_t returned;
    SemaphoreHandle_t flushed;
    audio_mixer_track_handle_t track;
    esp_err_t result;
    bool fail;
} output_fault_t;

/* The serial Unity fixture publishes one borrowed, one-shot fault to the codec writer. */
static _Atomic(output_fault_t *) s_output_fault;

esp_err_t audio_test_codec_filter_output(const void *data, size_t bytes)
{
    output_fault_t *fault = atomic_load(&s_output_fault);
    if (!fault) {
        return ESP_OK;
    }
    const uint8_t *pcm = data;
    bool nonzero = false;
    for (size_t i = 0; i < bytes && !nonzero; ++i) {
        nonzero = pcm[i] != 0;
    }
    if (!nonzero || !atomic_compare_exchange_strong(&s_output_fault, &fault, NULL)) {
        return ESP_OK;
    }
    xSemaphoreGive(fault->entered);
    xSemaphoreTake(fault->release, portMAX_DELAY);
    esp_err_t err = fault->fail ? ESP_FAIL : ESP_OK;
    xSemaphoreGive(fault->returned);
    return err;
}

static void flush_task(void *arg)
{
    output_fault_t *fault = arg;
    fault->result = audio_mixer_track_flush(fault->track);
    xSemaphoreGive(fault->flushed);
    vTaskDelete(NULL);
}

TEST_CASE("audio drain waits for in-flight codec writes and propagates failures", "[audio][hub]")
{
    audio_mixer_handle_t mixer = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_get_mixer(&mixer));
    for (int mode = 0; mode < 3; ++mode) {
        output_fault_t fault = {.fail = mode != 0, .result = ESP_ERR_INVALID_STATE};
        fault.entered = xSemaphoreCreateBinary();
        fault.release = xSemaphoreCreateBinary();
        fault.returned = xSemaphoreCreateBinary();
        fault.flushed = xSemaphoreCreateBinary();
        bool allocated = fault.entered && fault.release && fault.returned && fault.flushed;
        esp_err_t opened = allocated ? audio_mixer_open_track(mixer, AUDIO_MIXER_TRACK_APP, "drain-fault", &fault.track) : ESP_ERR_NO_MEM;
        BaseType_t entered = pdFALSE, joined = pdFALSE, premature = pdFALSE;
        bool launched = false;
        audio_mixer_track_status_t status = {0};
        if (opened == ESP_OK) {
            int16_t pcm[32];
            for (size_t i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i) {
                pcm[i] = 1000;
            }
            atomic_store(&s_output_fault, &fault);
            size_t sent = audio_mixer_track_try_write(fault.track, pcm, sizeof(pcm));
            if (sent == sizeof(pcm)) {
                entered = xSemaphoreTake(fault.entered, pdMS_TO_TICKS(1000));
            }
            if (entered) {
                audio_mixer_track_get_status(fault.track, &status);
                launched = xTaskCreate(flush_task, "drain-test", 3072, &fault, 5, NULL) == pdPASS;
                if (launched) {
                    premature = xSemaphoreTake(fault.flushed, pdMS_TO_TICKS(30));
                }
            }
            if (mode == 2) {
                audio_mixer_track_stop(fault.track);
            }
            /* Release the writer before any Unity assertion can unwind the fixture. */
            bool claimed = atomic_exchange(&s_output_fault, NULL) == NULL;
            xSemaphoreGive(fault.release);
            if (claimed) {
                xSemaphoreTake(fault.returned, portMAX_DELAY);
            }
            if (launched) {
                joined = premature || xSemaphoreTake(fault.flushed, pdMS_TO_TICKS(6000));
            }
            if (launched && !joined) {
                xSemaphoreTake(fault.flushed, portMAX_DELAY);
            }
            audio_mixer_close_track(fault.track);
            fault.track = NULL;
        }
        if (fault.entered) {
            vSemaphoreDelete(fault.entered);
            fault.entered = NULL;
        }
        if (fault.release) {
            vSemaphoreDelete(fault.release);
            fault.release = NULL;
        }
        if (fault.returned) {
            vSemaphoreDelete(fault.returned);
            fault.returned = NULL;
        }
        if (fault.flushed) {
            vSemaphoreDelete(fault.flushed);
            fault.flushed = NULL;
        }
        TEST_ASSERT_EQUAL(ESP_OK, opened);
        TEST_ASSERT_TRUE(entered);
        TEST_ASSERT_TRUE(launched);
        TEST_ASSERT_FALSE_MESSAGE(premature, "drain completed before codec write returned");
        TEST_ASSERT_TRUE(joined);
        TEST_ASSERT_EQUAL(0, status.queued_bytes);
        TEST_ASSERT_GREATER_THAN(0, status.in_flight_bytes);
        TEST_ASSERT_EQUAL(mode == 2 ? ESP_ERR_INVALID_STATE : mode == 1 ? ESP_FAIL : ESP_OK, fault.result);
    }
}

TEST_CASE("audio conversion preserves PCM across split input and EOF", "[audio][hub][converter]")
{
    const uint32_t rates[][2] = {{16000, 48000}, {48000, 16000}, {44100, 48000}, {11025, 48000}, {24000, 16000}, {8000, 192000}, {192000, 8000}};
    const size_t input_frames = 137 * 138 / 2 + 1;
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); ++r) {
        audio_format_t source = {.sample_rate = rates[r][0], .channels = 1, .bits = 16, .bytes_per_frame = 2};
        audio_format_t dest = {.sample_rate = rates[r][1], .channels = 2, .bits = 16, .bytes_per_frame = 4};
        uint64_t scaled = (uint64_t)input_frames * dest.sample_rate;
        size_t first = scaled / source.sample_rate, last = first + (scaled % source.sample_rate != 0);
        size_t capacity = (last + 1) * dest.bytes_per_frame;
        int16_t *pcm = audio_work_alloc(input_frames * sizeof(*pcm));
        uint8_t *split = audio_work_alloc(capacity);
        audio_converter_t converter = {0}, reference = {0};
        esp_err_t err = pcm && split ? ESP_OK : ESP_ERR_NO_MEM;
        if (err == ESP_OK) {
            for (size_t i = 0; i < input_frames; ++i) {
                pcm[i] = (int)(i * 127 % 6000) - 3000;
            }
            err = audio_converter_create(&converter, &source, &dest);
        }
        size_t offset = 0, total = 0;
        uint8_t *output = NULL;
        uint32_t bytes = 0;
        for (size_t n = 1; err == ESP_OK && offset < input_frames; ++n) {
            size_t count = n <= 137 ? n : 1;
            if (count > input_frames - offset) {
                count = input_frames - offset;
            }
            err = audio_converter_process(&converter, (const uint8_t *)(pcm + offset), count * sizeof(*pcm), &output, &bytes);
            if (err == ESP_OK && bytes > capacity - total) {
                err = ESP_ERR_INVALID_SIZE;
            }
            if (err == ESP_OK) {
                memcpy(split + total, output, bytes);
                total += bytes;
                offset += count;
            }
        }
        if (err == ESP_OK) {
            err = audio_converter_finish(&converter, &output, &bytes);
            if (err == ESP_OK && bytes <= capacity - total) {
                if (bytes) {
                    memcpy(split + total, output, bytes);
                }
                total += bytes;
            } else if (err == ESP_OK) {
                err = ESP_ERR_INVALID_SIZE;
            }
        }
        if (err == ESP_OK) {
            err = audio_converter_create(&reference, &source, &dest);
        }
        if (err == ESP_OK) {
            err = audio_converter_process(&reference, (const uint8_t *)pcm, input_frames * sizeof(*pcm), &output, &bytes);
        }
        size_t body = bytes;
        bool same = err == ESP_OK && bytes <= total && memcmp(split, output, bytes) == 0;
        if (err == ESP_OK) {
            err = audio_converter_finish(&reference, &output, &bytes);
        }
        same = same && err == ESP_OK && body + bytes == total && (!bytes || memcmp(split + body, output, bytes) == 0);
        audio_converter_destroy(&converter);
        audio_converter_destroy(&reference);
        free(pcm); pcm = NULL; free(split); split = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, err);
        TEST_ASSERT_TRUE(same);
        TEST_ASSERT_GREATER_OR_EQUAL(first * dest.bytes_per_frame, total);
        TEST_ASSERT_LESS_OR_EQUAL(last * dest.bytes_per_frame, total);
    }
}

static _Atomic bool s_fail_input;

esp_err_t audio_test_codec_filter_input(void)
{
    return atomic_exchange(&s_fail_input, false) ? ESP_FAIL : ESP_OK;
}

TEST_CASE("audio input preserves queued frames before publishing a sticky codec failure", "[audio][hub][input_error]")
{
    audio_format_t format = {.sample_rate = 16000, .channels = 1, .bits = 16, .bytes_per_frame = 2};
    audio_input_handle_t input = NULL;
    esp_err_t created = audio_input_create(&format, 100, &input);
    size_t available = 0; uint64_t dropped = 0;
    if (created == ESP_OK) {
        for (int i = 0; i < 200 && !available; ++i) {
            audio_input_status(input, &available, &dropped);
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    esp_err_t error = ESP_OK;
    if (created == ESP_OK && available) {
        atomic_store(&s_fail_input, true);
        for (int i = 0; i < 200 && error == ESP_OK; ++i) {
            error = audio_input_error(input);
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    atomic_store(&s_fail_input, false);
    int16_t pcm[320];
    size_t read = input ? audio_input_read(input, pcm, sizeof(pcm)) : 0;
    if (input) {
        audio_input_flush(input);
    }
    size_t empty = input ? audio_input_read(input, pcm, sizeof(pcm)) : 1;
    audio_input_delete(input); input = NULL;
    esp_err_t reopened = audio_input_create(&format, 100, &input);
    size_t recovered = 0;
    if (reopened == ESP_OK) {
        for (int i = 0; i < 200 && !recovered; ++i) {
            recovered = audio_input_read(input, pcm, sizeof(pcm));
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    esp_err_t recovered_error = input ? audio_input_error(input) : ESP_FAIL;
    audio_input_delete(input); input = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, created);
    TEST_ASSERT_GREATER_THAN(0, available);
    TEST_ASSERT_EQUAL(ESP_FAIL, error);
    TEST_ASSERT_GREATER_THAN(0, read);
    TEST_ASSERT_EQUAL(0, empty);
    TEST_ASSERT_EQUAL(ESP_OK, reopened);
    TEST_ASSERT_GREATER_THAN(0, recovered);
    TEST_ASSERT_EQUAL(ESP_OK, recovered_error);
}

TEST_CASE("audio converter flushes pending_frames near block boundary and capture rejects closed dropped_bytes", "[audio][hub][regression]")
{
    /* Verify converter finish when pending_frames == block_frames - 1 (downsampling & two-stage). */
    const uint32_t rates[][2] = {{192000, 8000}, {48000, 11025}, {8000, 96000}};
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); ++r) {
        audio_format_t source = {.sample_rate = rates[r][0], .channels = 1, .bits = 16, .bytes_per_frame = 2};
        audio_format_t dest = {.sample_rate = rates[r][1], .channels = 2, .bits = 32, .bytes_per_frame = 8};
        audio_converter_t converter = {0};
        TEST_ASSERT_EQUAL(ESP_OK, audio_converter_create(&converter, &source, &dest));
        size_t input_frames = converter.block_frames * 2 - 1;
        int16_t *pcm = audio_work_alloc(input_frames * sizeof(*pcm));
        TEST_ASSERT_NOT_NULL(pcm);
        for (size_t i = 0; i < input_frames; ++i) {
            pcm[i] = (int16_t)((i * 97) % 4000 - 2000);
        }
        uint8_t *out = NULL;
        uint32_t bytes = 0;
        esp_err_t proc_err = audio_converter_process(&converter, (const uint8_t *)pcm, (uint32_t)(input_frames * sizeof(*pcm)), &out, &bytes);
        size_t total = bytes;
        esp_err_t fin_err = proc_err == ESP_OK ? audio_converter_finish(&converter, &out, &bytes) : proc_err;
        total += bytes;
        uint64_t scaled = (uint64_t)input_frames * dest.sample_rate;
        size_t first = scaled / source.sample_rate;
        size_t last = first + (scaled % source.sample_rate != 0);
        audio_converter_destroy(&converter);
        free(pcm);
        pcm = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, proc_err);
        TEST_ASSERT_EQUAL(ESP_OK, fin_err);
        TEST_ASSERT_GREATER_OR_EQUAL(first * dest.bytes_per_frame, total);
        TEST_ASSERT_LESS_OR_EQUAL(last * dest.bytes_per_frame, total);
    }

    audio_capture_handle_t capture = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_get_capture(&capture));
    audio_capture_sub_handle_t sub = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_open_subscriber(capture, AUDIO_CAPTURE_SUB_APP, NULL, "regression", &sub));
    uint64_t dropped = 0;
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_sub_get_dropped_bytes(sub, &dropped));
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_close_subscriber(sub));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, audio_capture_sub_get_dropped_bytes(sub, &dropped));

    audio_mixer_handle_t mixer = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, audio_hub_get_mixer(&mixer));
    bool out_muted = true, in_muted = true;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, audio_mixer_get_output_mute(mixer, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, audio_capture_get_input_mute(capture, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, audio_mixer_get_output_mute(mixer, &out_muted));
    TEST_ASSERT_EQUAL(ESP_OK, audio_mixer_set_output_mute(mixer, true));
    TEST_ASSERT_EQUAL(ESP_OK, audio_mixer_get_output_mute(mixer, &out_muted));
    TEST_ASSERT_TRUE(out_muted);
    TEST_ASSERT_EQUAL(ESP_OK, audio_mixer_set_output_mute(mixer, false));
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_get_input_mute(capture, &in_muted));
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_set_input_mute(capture, true));
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_get_input_mute(capture, &in_muted));
    TEST_ASSERT_TRUE(in_muted);
    TEST_ASSERT_EQUAL(ESP_OK, audio_capture_set_input_mute(capture, false));
}
