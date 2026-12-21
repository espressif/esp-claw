/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "image_gen_internal.h"
#include "image_gen_settings.h"
#include "mbedtls/base64.h"
#include "mock_http_client.h"
#include "unity.h"

/* Minimal valid 16x8 PNG header + IHDR chunk (33 bytes) for signature/dimension checks. */
static const uint8_t s_sample_png[] = {
    0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
    0x00, 0x00, 0x00, 0x10, /* width = 16 */
    0x00, 0x00, 0x00, 0x08, /* height = 8 */
    0x08, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

/* Minimal valid JPEG with SOF0 marker (width = 32, height = 24). */
static const uint8_t s_sample_jpg[] = {
    0xFF, 0xD8,
    0xFF, 0xC0, 0x00, 0x0B, 0x08,
    0x00, 0x18, /* height = 24 */
    0x00, 0x20, /* width = 32 */
    0x01, 0x01, 0x11, 0x00,
    0xFF, 0xD9,
};

static lua_image_gen_handle_t s_module;
static image_gen_config_t s_config;

static esp_err_t install_module(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    s_config = (image_gen_config_t) {
        .backend_type = "openai_images",
        .model = "gpt-image-1",
        .base_url = "https://api.example.test/v1",
        .api_key = "secret-key-1",
        .auth_type = "bearer",
        .timeout_ms = 5000,
    };
    return lua_module_image_gen_register(runtime, &s_config, &s_module);
}

static void write_bytes_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(len, fwrite(data, 1, len, f));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

static bool mem_contains(const uint8_t *haystack, size_t hlen, const uint8_t *needle, size_t nlen)
{
    if (nlen == 0 || nlen > hlen) {
        return false;
    }
    for (size_t i = 0; i <= hlen - nlen; ++i) {
        if (memcmp(haystack + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static void assert_file_equals(const char *path, const uint8_t *expected, size_t expected_len)
{
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    uint8_t *actual = malloc(expected_len + 16);
    TEST_ASSERT_NOT_NULL(actual);
    size_t got = fread(actual, 1, expected_len + 16, f);
    fclose(f);
    TEST_ASSERT_EQUAL(expected_len, got);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, actual, expected_len);
    free(actual);
}

void claw_test_case_setup(void)
{
    s_module = NULL;
    mock_http_reset();
}

void claw_test_case_teardown(void)
{
    mock_http_release_pause();
    esp_err_t err = claw_test_lua_end();
    s_module = NULL;
    mock_http_reset();
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}

TEST_CASE("image_gen_settings validates empty, partial, scheme, and auth_type", "[image_gen]")
{
    image_gen_settings_t settings = {0};
    const char *msg = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, image_gen_settings_validate(&settings, &msg));
    TEST_ASSERT_FALSE(image_gen_settings_is_configured(&settings));

    strcpy(settings.image_gen_backend_type, "openai_images");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, image_gen_settings_validate(&settings, &msg));
    TEST_ASSERT_NOT_NULL(msg);

    strcpy(settings.image_gen_model, "gpt-image-1");
    strcpy(settings.image_gen_base_url, "ftp://invalid.test");
    strcpy(settings.image_gen_api_key, "sk-test");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, image_gen_settings_validate(&settings, &msg));

    strcpy(settings.image_gen_base_url, "https://api.example.test/v1");
    TEST_ASSERT_EQUAL(ESP_OK, image_gen_settings_validate(&settings, &msg));

    settings.image_gen_api_key[0] = '\0';
    strcpy(settings.image_gen_auth_type, "none");
    TEST_ASSERT_EQUAL(ESP_OK, image_gen_settings_validate(&settings, &msg));
}

TEST_CASE("image_gen.generate streams chunked b64_json with escapes and probes dimensions", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));

    /* Insert a JSON-escaped slash if present or check streaming across tiny 7-byte chunks. */
    char json_resp[512];
    int n = snprintf(json_resp, sizeof(json_resp),
                     "{\"created\":1,\"data\":[{\"b64_json\" : \"%s\",\"revised_prompt\":\"pixel robot\"}]}",
                     (const char *)b64);
    TEST_ASSERT(n > 0 && n < (int)sizeof(json_resp));

    mock_http_reply_t reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .chunk_size = 7,
    };
    mock_http_enqueue_reply(&reply);

    char out_path[256];
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/nested/gen.png", claw_test_runner_root()) < (int)sizeof(out_path));
    char code[512];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "prompt='pixel robot', output_path=[=[%s]=], size='1024x1024', quality='low', format='png'})",
                         out_path) < (int)sizeof(code));

    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out_path, s_sample_png, sizeof(s_sample_png));

    TEST_ASSERT_EQUAL_UINT(1, mock_http_record_count());
    const mock_http_recorded_t *rec = mock_http_record_at(0);
    TEST_ASSERT_EQUAL_STRING("https://api.example.test/v1/images/generations", rec->url);
    TEST_ASSERT_EQUAL_STRING("Bearer secret-key-1", rec->auth_header);
    TEST_ASSERT_EQUAL_STRING("application/json", rec->content_type);
    TEST_ASSERT_EQUAL(rec->open_write_len, (int)rec->req_body_len);

    cJSON *sent = cJSON_Parse((const char *)rec->req_body);
    TEST_ASSERT_NOT_NULL(sent);
    TEST_ASSERT_EQUAL_STRING("gpt-image-1", cJSON_GetStringValue(cJSON_GetObjectItem(sent, "model")));
    TEST_ASSERT_EQUAL_STRING("pixel robot", cJSON_GetStringValue(cJSON_GetObjectItem(sent, "prompt")));
    TEST_ASSERT_EQUAL_STRING("1024x1024", cJSON_GetStringValue(cJSON_GetObjectItem(sent, "size")));
    TEST_ASSERT_EQUAL_STRING("low", cJSON_GetStringValue(cJSON_GetObjectItem(sent, "quality")));
    TEST_ASSERT_EQUAL_STRING("png", cJSON_GetStringValue(cJSON_GetObjectItem(sent, "output_format")));
    cJSON_Delete(sent);

    /* Probe directly to verify dimensions were extracted as well. */
    char mime[32] = {0};
    uint32_t w = 0, h = 0;
    TEST_ASSERT_EQUAL(ESP_OK, image_gen_probe_image_file(out_path, mime, sizeof(mime), &w, &h));
    TEST_ASSERT_EQUAL_STRING("image/png", mime);
    TEST_ASSERT_EQUAL_UINT32(16, w);
    TEST_ASSERT_EQUAL_UINT32(8, h);
}

TEST_CASE("image_gen.generate downloads url without leaking credentials and blocks HTTPS downgrade", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    static const char *const url_json =
        "{\"data\":[{\"url\":\"https://cdn.example.test/tmp/1.jpg\",\"revised_prompt\":\"sunset\"}]}";
    mock_http_reply_t r0 = {
        .status_code = 200,
        .body = (const uint8_t *)url_json,
        .body_len = strlen(url_json),
    };
    mock_http_reply_t r1 = {
        .status_code = 302,
        .location = "https://oss.example.test/final/1.jpg",
    };
    mock_http_reply_t r2 = {
        .status_code = 200,
        .body = s_sample_jpg,
        .body_len = sizeof(s_sample_jpg),
        .chunk_size = 5,
    };
    mock_http_enqueue_reply(&r0);
    mock_http_enqueue_reply(&r1);
    mock_http_enqueue_reply(&r2);

    char out_path[256];
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/downloaded.jpg", claw_test_runner_root()) < (int)sizeof(out_path));
    char code[512];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local r, e = require('image_gen').generate({prompt='sunset', output_path=[=[%s]=]})\n"
                         "assert(r and r.width == 32 and r.height == 24 and r.revised_prompt == 'sunset')\n"
                         "return r",
                         out_path) < (int)sizeof(code));

    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/jpeg\"");
    assert_file_equals(out_path, s_sample_jpg, sizeof(s_sample_jpg));

    TEST_ASSERT_EQUAL_UINT(3, mock_http_record_count());
    TEST_ASSERT_EQUAL_STRING("Bearer secret-key-1", mock_http_record_at(0)->auth_header);
    /* Remote download hops must never receive Authorization or X-API-Key headers. */
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(1)->auth_header);
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(1)->api_key_header);
    TEST_ASSERT_EQUAL_STRING("https://oss.example.test/final/1.jpg", mock_http_record_at(2)->url);
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(2)->auth_header);
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(2)->api_key_header);

    /* HTTPS -> HTTP downgrade redirect must be refused. */
    mock_http_reset();
    mock_http_reply_t d0 = {
        .status_code = 200,
        .body = (const uint8_t *)url_json,
        .body_len = strlen(url_json),
    };
    mock_http_reply_t d1 = {
        .status_code = 302,
        .location = "http://insecure.example.test/final/1.jpg",
    };
    mock_http_enqueue_reply(&d0);
    mock_http_enqueue_reply(&d1);

    char bad_path[256];
    TEST_ASSERT(snprintf(bad_path, sizeof(bad_path), "%s/downgrade.jpg", claw_test_runner_root()) < (int)sizeof(bad_path));
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({prompt='sunset', output_path=[=[%s]=]})",
                         bad_path) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "invalid_response");
    struct stat st = {0};
    TEST_ASSERT_NOT_EQUAL(0, stat(bad_path, &st));
}

TEST_CASE("image_gen.generate streams multipart edit with image and mask and replaces existing output", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    char src_path[256];
    char mask_path[256];
    char out_path[256];
    TEST_ASSERT(snprintf(src_path, sizeof(src_path), "%s/photo.jpg", claw_test_runner_root()) < (int)sizeof(src_path));
    TEST_ASSERT(snprintf(mask_path, sizeof(mask_path), "%s/mask.png", claw_test_runner_root()) < (int)sizeof(mask_path));
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/styled.png", claw_test_runner_root()) < (int)sizeof(out_path));

    write_bytes_file(src_path, s_sample_jpg, sizeof(s_sample_jpg));
    write_bytes_file(mask_path, s_sample_png, sizeof(s_sample_png));
    /* Pre-create output file to exercise replacement semantics. */
    write_bytes_file(out_path, (const uint8_t *)"old", 3);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[384];
    int n = snprintf(json_resp, sizeof(json_resp), "{\"data\":[{\"b64_json\":\"%s\"}]}", (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
    };
    mock_http_enqueue_reply(&reply);

    char code[768];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "image=[=[%s]=], mask=[=[%s]=], prompt='watercolor style', output_path=[=[%s]=], size='512x512'})",
                         src_path, mask_path, out_path) < (int)sizeof(code));

    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out_path, s_sample_png, sizeof(s_sample_png));

    TEST_ASSERT_EQUAL_UINT(1, mock_http_record_count());
    const mock_http_recorded_t *rec = mock_http_record_at(0);
    TEST_ASSERT_EQUAL_STRING("https://api.example.test/v1/images/edits", rec->url);
    TEST_ASSERT_NOT_NULL(strstr(rec->content_type, "multipart/form-data; boundary="));
    TEST_ASSERT_EQUAL(rec->open_write_len, (int)rec->req_body_len);
    TEST_ASSERT_NOT_NULL(strstr((const char *)rec->req_body, "name=\"model\"\r\n\r\ngpt-image-1\r\n"));
    TEST_ASSERT_NOT_NULL(strstr((const char *)rec->req_body, "name=\"prompt\"\r\n\r\nwatercolor style\r\n"));
    const char *image_hdr = "name=\"image\"; filename=\"photo.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n";
    const char *mask_hdr = "name=\"mask\"; filename=\"mask.png\"\r\nContent-Type: image/png\r\n\r\n";
    TEST_ASSERT_TRUE(mem_contains(rec->req_body, rec->req_body_len, (const uint8_t *)image_hdr, strlen(image_hdr)));
    TEST_ASSERT_TRUE(mem_contains(rec->req_body, rec->req_body_len, s_sample_jpg, sizeof(s_sample_jpg)));
    TEST_ASSERT_TRUE(mem_contains(rec->req_body, rec->req_body_len, (const uint8_t *)mask_hdr, strlen(mask_hdr)));
    TEST_ASSERT_TRUE(mem_contains(rec->req_body, rec->req_body_len, s_sample_png, sizeof(s_sample_png)));

    /* mask without image is rejected as an argument error. */
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "mask=[=[%s]=], prompt='no image', output_path=[=[%s]=]})",
                         mask_path, out_path) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "mask requires image");
}

TEST_CASE("image_gen enforces busy admission, hot reconfigure snapshots, limits, and errors", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[384];
    int n = snprintf(json_resp, sizeof(json_resp), "{\"data\":[{\"b64_json\":\"%s\"}]}", (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t paused_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .pause_before_read = true,
    };
    mock_http_reply_t next_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
    };
    mock_http_enqueue_reply(&paused_reply);
    mock_http_enqueue_reply(&next_reply);

    char out1[256];
    char out2[256];
    TEST_ASSERT(snprintf(out1, sizeof(out1), "%s/out1.png", claw_test_runner_root()) < (int)sizeof(out1));
    TEST_ASSERT(snprintf(out2, sizeof(out2), "%s/out2.png", claw_test_runner_root()) < (int)sizeof(out2));

    char code1[384];
    char code2[384];
    TEST_ASSERT(snprintf(code1, sizeof(code1),
                         "return require('image_gen').generate({prompt='first', output_path=[=[%s]=]})", out1) < (int)sizeof(code1));
    TEST_ASSERT(snprintf(code2, sizeof(code2),
                         "return require('image_gen').generate({prompt='second', output_path=[=[%s]=]})", out2) < (int)sizeof(code2));

    claw_lua_job_id_t id;
    claw_test_lua_submit_code(code1, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_is_paused(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_is_paused());

    /* Hot-reconfigure while first call is in flight; second concurrent call must fail with busy. */
    s_config.model = "gpt-image-2";
    s_config.api_key = "secret-key-2";
    s_config.auth_type = "api-key";
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &s_config));

    claw_test_lua_expect_code(code2, NULL, CLAW_LUA_JOB_FAILED, "busy");
    mock_http_release_pause();
    claw_test_lua_wait(id, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");

    /* Subsequent call must pick up the new snapshot (X-API-Key + gpt-image-2). */
    claw_test_lua_expect_code(code2, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    TEST_ASSERT_EQUAL_UINT(2, mock_http_record_count());
    TEST_ASSERT_EQUAL_STRING("Bearer secret-key-1", mock_http_record_at(0)->auth_header);
    TEST_ASSERT_EQUAL_STRING("secret-key-2", mock_http_record_at(1)->api_key_header);
    TEST_ASSERT_NOT_NULL(strstr((const char *)mock_http_record_at(1)->req_body, "\"gpt-image-2\""));

    /* Output max_bytes limit rejects oversized decoded image. */
    mock_http_reset();
    mock_http_enqueue_reply(&next_reply);
    char small_out[256];
    TEST_ASSERT(snprintf(small_out, sizeof(small_out), "%s/too_big.png", claw_test_runner_root()) < (int)sizeof(small_out));
    char limit_code[384];
    TEST_ASSERT(snprintf(limit_code, sizeof(limit_code),
                         "return require('image_gen').generate({prompt='big', output_path=[=[%s]=], max_bytes=16})",
                         small_out) < (int)sizeof(limit_code));
    claw_test_lua_expect_code(limit_code, NULL, CLAW_LUA_JOB_FAILED, "too_large");

    /* Provider HTTP 400 error surfaces error.message. */
    mock_http_reset();
    static const char *const err_json = "{\"error\":{\"message\":\"content policy violation\"}}";
    mock_http_reply_t err_reply = {
        .status_code = 400,
        .body = (const uint8_t *)err_json,
        .body_len = strlen(err_json),
    };
    mock_http_enqueue_reply(&err_reply);
    claw_test_lua_expect_code(code2, NULL, CLAW_LUA_JOB_FAILED, "content policy violation");

    /* Path access, strict string typing, and unknown option validation. */
    claw_test_lua_expect_code("return require('image_gen').generate({prompt='x', output_path='/etc/evil.png'})",
                              NULL, CLAW_LUA_JOB_FAILED, "path_denied");
    claw_test_lua_expect_code("return require('image_gen').generate({prompt=123, output_path='/tmp/a.png'})",
                              NULL, CLAW_LUA_JOB_FAILED, "prompt must be");
    claw_test_lua_expect_code("return require('image_gen').generate({prompt='x', output_path='/tmp/a.png', bogus=1})",
                              NULL, CLAW_LUA_JOB_FAILED, "unknown option key");

    /* Malformed base64 with trailing data after '=' padding is rejected. */
    mock_http_reset();
    static const char *const bad_b64_json = "{\"data\":[{\"b64_json\":\"AA==AAAA\"}]}";
    mock_http_reply_t bad_b64_reply = {
        .status_code = 200,
        .body = (const uint8_t *)bad_b64_json,
        .body_len = strlen(bad_b64_json),
    };
    mock_http_enqueue_reply(&bad_b64_reply);
    claw_test_lua_expect_code(code2, NULL, CLAW_LUA_JOB_FAILED, "invalid_response");

    /* Clearing configuration yields not_configured. */
    image_gen_config_t empty = {0};
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &empty));
    claw_test_lua_expect_code(code2, NULL, CLAW_LUA_JOB_FAILED, "not_configured");
}

TEST_CASE("image_gen.start integrates with wait.any, status, and idempotent wait/close", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[384];
    int n = snprintf(json_resp, sizeof(json_resp),
                     "{\"data\":[{\"b64_json\":\"%s\",\"revised_prompt\":\"async icon\"}]}",
                     (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t paused_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .chunk_size = 9,
        .pause_before_read = true,
    };
    mock_http_enqueue_reply(&paused_reply);

    char out_path[256];
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/async.png", claw_test_runner_root()) < (int)sizeof(out_path));
    char code[1024];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local image_gen = require('image_gen')\n"
                         "local wait = require('wait')\n"
                         "local task <close> = assert(image_gen.start({prompt='async icon', output_path=[=[%s]=]}))\n"
                         "local st0 = task:status()\n"
                         "assert(st0.state == 'running' and st0.elapsed_ms >= 0 and st0.bytes == 0)\n"
                         "local r0 = wait.any({ task }, 15)\n"
                         "assert(r0[task] == nil)\n"
                         "local r1 = wait.any({ task }, 3000)\n"
                         "assert(r1[task] == true)\n"
                         "local st1 = task:status()\n"
                         "assert(st1.state == 'done' and st1.bytes == %zu)\n"
                         "local res1 = assert(task:wait())\n"
                         "local res2 = assert(task:wait())\n"
                         "assert(res1.path == res2.path and res1.bytes == %zu and res1.revised_prompt == 'async icon')\n"
                         "assert(task:close() == true and task:close() == true)\n"
                         "local ok = pcall(function() return task:status() end)\n"
                         "assert(not ok)\n"
                         "return res1\n",
                         out_path, sizeof(s_sample_png), sizeof(s_sample_png)) < (int)sizeof(code));

    claw_lua_job_id_t id;
    claw_test_lua_submit_code(code, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_is_paused(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_is_paused());
    /* Let the first 15 ms wait.any timeout elapse before unblocking the HTTP reply. */
    vTaskDelay(pdMS_TO_TICKS(40));
    mock_http_release_pause();

    claw_test_lua_wait(id, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out_path, s_sample_png, sizeof(s_sample_png));
}

TEST_CASE("image_gen task cancel and close detach immediately without blocking or committing output", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[384];
    int n = snprintf(json_resp, sizeof(json_resp), "{\"data\":[{\"b64_json\":\"%s\"}]}", (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t paused_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .pause_before_read = true,
    };
    mock_http_reply_t next_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
    };
    mock_http_enqueue_reply(&paused_reply);
    mock_http_enqueue_reply(&next_reply);

    char cancelled_path[256];
    char after_path[256];
    TEST_ASSERT(snprintf(cancelled_path, sizeof(cancelled_path), "%s/cancelled.png", claw_test_runner_root()) < (int)sizeof(cancelled_path));
    TEST_ASSERT(snprintf(after_path, sizeof(after_path), "%s/after_cancel.png", claw_test_runner_root()) < (int)sizeof(after_path));

    char code[1024];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local image_gen = require('image_gen')\n"
                         "local wait = require('wait')\n"
                         "local task = assert(image_gen.start({prompt='cancel me', output_path=[=[%s]=]}))\n"
                         "assert(wait.any({ task }, 20)[task] == nil)\n"
                         "assert(task:cancel() == true)\n"
                         "assert(task:status().state == 'cancelled')\n"
                         "assert(wait.any({ task }, 100)[task] == true)\n"
                         "local res, err = task:wait()\n"
                         "assert(res == nil and err.code == 'cancelled')\n"
                         "local t2, busy_err = image_gen.start({prompt='while draining', output_path=[=[%s]=]})\n"
                         "assert(t2 == nil and busy_err.code == 'busy')\n"
                         "assert(task:close() == true)\n"
                         "return true\n",
                         cancelled_path, after_path) < (int)sizeof(code));

    /* Job finishes immediately while mock HTTP is still paused. */
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "true");
    TEST_ASSERT_TRUE(mock_http_is_paused());

    /* Release paused background worker; it must drop output and release admission. */
    mock_http_release_pause();
    for (unsigned i = 0; i < 5000 && mock_http_active() > 0; ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());

    struct stat st = {0};
    TEST_ASSERT_NOT_EQUAL(0, stat(cancelled_path, &st));

    char follow_code[384];
    TEST_ASSERT(snprintf(follow_code, sizeof(follow_code),
                         "return require('image_gen').generate({prompt='after cancel', output_path=[=[%s]=]})",
                         after_path) < (int)sizeof(follow_code));
    claw_test_lua_expect_code(follow_code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(after_path, s_sample_png, sizeof(s_sample_png));
}

TEST_CASE("image_gen.generate stops immediately on Lua job cancellation", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[384];
    int n = snprintf(json_resp, sizeof(json_resp), "{\"data\":[{\"b64_json\":\"%s\"}]}", (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t paused_reply = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .pause_before_read = true,
    };
    mock_http_enqueue_reply(&paused_reply);

    char out_path[256];
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/job_cancelled.png", claw_test_runner_root()) < (int)sizeof(out_path));
    char code[384];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({prompt='stop me', output_path=[=[%s]=]})",
                         out_path) < (int)sizeof(code));

    claw_lua_job_id_t id;
    claw_test_lua_submit_code(code, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_is_paused(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_is_paused());

    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(claw_test_lua_runtime(), id, claw_test_lua_context()));
    /* Job terminates immediately without waiting for mock HTTP to unblock. */
    claw_test_lua_wait(id, CLAW_LUA_JOB_STOPPED, NULL);

    mock_http_release_pause();
    for (unsigned i = 0; i < 5000 && mock_http_active() > 0; ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    struct stat st = {0};
    TEST_ASSERT_NOT_EQUAL(0, stat(out_path, &st));
}

TEST_CASE("image_gen.info reports configured, busy, backend, and model without leaking secrets", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    claw_test_lua_expect_code(
        "local info = require('image_gen').info()\n"
        "assert(info.configured == true and info.busy == false)\n"
        "assert(info.backend == 'openai_images' and info.model == 'gpt-image-1')\n"
        "assert(info.api_key == nil and info.base_url == nil)\n"
        "return info",
        NULL, CLAW_LUA_JOB_DONE, "\"backend\":\"openai_images\"");

    /* Verify busy becomes true while an async task is in flight. */
    unsigned char b64[128] = {0};
    size_t b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(b64, sizeof(b64), &b64_len, s_sample_png, sizeof(s_sample_png)));
    char json_resp[256];
    int n = snprintf(json_resp, sizeof(json_resp), "{\"data\":[{\"b64_json\":\"%s\"}]}", (const char *)b64);
    TEST_ASSERT(n > 0);

    mock_http_reply_t paused = {
        .status_code = 200,
        .body = (const uint8_t *)json_resp,
        .body_len = (size_t)n,
        .pause_before_read = true,
    };
    mock_http_enqueue_reply(&paused);

    char out_path[256];
    TEST_ASSERT(snprintf(out_path, sizeof(out_path), "%s/info_busy.png", claw_test_runner_root()) < (int)sizeof(out_path));
    char code[512];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local ig = require('image_gen')\n"
                         "local t <close> = assert(ig.start({prompt='busy check', output_path=[=[%s]=]}))\n"
                         "local i = ig.info()\n"
                         "assert(i.configured == true and i.busy == true)\n"
                         "return i\n",
                         out_path) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"busy\":true");

    mock_http_release_pause();
    for (unsigned i = 0; i < 5000 && mock_http_active() > 0; ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    image_gen_config_t empty = {0};
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &empty));
    claw_test_lua_expect_code(
        "local info = require('image_gen').info()\n"
        "assert(info.configured == false and info.busy == false and info.backend == nil and info.model == nil)\n"
        "return info",
        NULL, CLAW_LUA_JOB_DONE, "\"configured\":false");
}

TEST_CASE("gemini backend supports text-to-image, streamed base64 image editing, and x-goog-api-key", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    image_gen_config_t gemini_cfg = {
        .backend_type = "gemini",
        .model = "gemini-2.5-flash-image",
        .base_url = "https://generativelanguage.googleapis.com/v1beta",
        .api_key = "gem-secret-1",
        .auth_type = "", /* Default for gemini must be x-goog-api-key */
        .timeout_ms = 5000,
    };
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &gemini_cfg));

    unsigned char png_b64[128] = {0};
    size_t png_b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(png_b64, sizeof(png_b64), &png_b64_len, s_sample_png, sizeof(s_sample_png)));

    /* Include an unrelated top-level "data" field to ensure only inlineData.data is stream-decoded. */
    char resp_json[512];
    int rn = snprintf(resp_json, sizeof(resp_json),
                      "{\"data\":\"not-base64\",\"candidates\":[{\"content\":{\"parts\":["
                      "{\"text\":\"gemini note\"},"
                      "{\"inlineData\":{\"mimeType\":\"image/png\",\"data\":\"%s\"}}"
                      "]}}]}",
                      (const char *)png_b64);
    TEST_ASSERT(rn > 0 && rn < (int)sizeof(resp_json));

    mock_http_reply_t r0 = {
        .status_code = 200,
        .body = (const uint8_t *)resp_json,
        .body_len = (size_t)rn,
        .chunk_size = 11,
    };
    mock_http_reply_t r1 = r0;
    mock_http_enqueue_reply(&r0);
    mock_http_enqueue_reply(&r1);

    char out1[256];
    char src_jpg[256];
    char out2[256];
    TEST_ASSERT(snprintf(out1, sizeof(out1), "%s/gem_t2i.png", claw_test_runner_root()) < (int)sizeof(out1));
    TEST_ASSERT(snprintf(src_jpg, sizeof(src_jpg), "%s/gem_src.jpg", claw_test_runner_root()) < (int)sizeof(src_jpg));
    TEST_ASSERT(snprintf(out2, sizeof(out2), "%s/gem_i2i.png", claw_test_runner_root()) < (int)sizeof(out2));
    write_bytes_file(src_jpg, s_sample_jpg, sizeof(s_sample_jpg));

    char code[768];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local ig = require('image_gen')\n"
                         "assert(ig.info().backend == 'gemini')\n"
                         "local r = assert(ig.generate({prompt='cyber cat', output_path=[=[%s]=], size='1024x576'}))\n"
                         "assert(r.revised_prompt == 'gemini note' and r.width == 16 and r.height == 8)\n"
                         "return r",
                         out1) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out1, s_sample_png, sizeof(s_sample_png));

    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "image=[=[%s]=], prompt='oil painting', output_path=[=[%s]=], size='16:9'})",
                         src_jpg, out2) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out2, s_sample_png, sizeof(s_sample_png));

    TEST_ASSERT_EQUAL_UINT(2, mock_http_record_count());
    const mock_http_recorded_t *rec0 = mock_http_record_at(0);
    TEST_ASSERT_EQUAL_STRING("https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash-image:generateContent",
                             rec0->url);
    TEST_ASSERT_EQUAL_STRING("gem-secret-1", rec0->goog_api_key_header);
    TEST_ASSERT_EQUAL_STRING("", rec0->auth_header);
    TEST_ASSERT_NOT_NULL(strstr((const char *)rec0->req_body, "\"aspectRatio\":\"16:9\""));

    /* Verify streamed base64 input image in second request. */
    const mock_http_recorded_t *rec1 = mock_http_record_at(1);
    TEST_ASSERT_EQUAL(rec1->open_write_len, (int)rec1->req_body_len);
    unsigned char jpg_b64[128] = {0};
    size_t jpg_b64_len = 0;
    TEST_ASSERT_EQUAL(0, mbedtls_base64_encode(jpg_b64, sizeof(jpg_b64), &jpg_b64_len, s_sample_jpg, sizeof(s_sample_jpg)));
    cJSON *sent1 = cJSON_Parse((const char *)rec1->req_body);
    TEST_ASSERT_NOT_NULL(sent1);
    cJSON *p0 = cJSON_GetArrayItem(
                    cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(sent1, "contents"), 0), "parts"), 0);
    cJSON *inl = cJSON_GetObjectItem(p0, "inlineData");
    TEST_ASSERT_EQUAL_STRING("image/jpeg", cJSON_GetStringValue(cJSON_GetObjectItem(inl, "mimeType")));
    TEST_ASSERT_EQUAL_STRING((const char *)jpg_b64, cJSON_GetStringValue(cJSON_GetObjectItem(inl, "data")));
    cJSON_Delete(sent1);

    /* Separate mask is rejected cleanly with unsupported. */
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "image=[=[%s]=], mask=[=[%s]=], prompt='masked', output_path=[=[%s]=]})",
                         src_jpg, out1, out2) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "unsupported");
}

TEST_CASE("dashscope backend supports wan2.6 sync multimodal and wanx async task polling", "[image_gen]")
{
    const claw_test_lua_config_t fixture = {.install = install_module};
    claw_test_lua_begin(&fixture);

    /* 1) Synchronous wan2.6 multimodal-generation (auto-normalizes /compatible-mode/v1 -> /api/v1). */
    image_gen_config_t ds_sync = {
        .backend_type = "dashscope",
        .model = "wan2.6-t2i",
        .base_url = "https://dashscope.aliyuncs.com/compatible-mode/v1",
        .api_key = "ds-key-1",
        .auth_type = "bearer",
        .timeout_ms = 5000,
    };
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &ds_sync));

    static const char *const sync_resp =
        "{\"output\":{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":["
        "{\"type\":\"image\",\"image\":\"https://oss.example.test/wan26.jpg\"}]}}]}}";
    mock_http_reply_t s0 = {
        .status_code = 200,
        .body = (const uint8_t *)sync_resp,
        .body_len = strlen(sync_resp),
    };
    mock_http_reply_t s1 = {
        .status_code = 200,
        .body = s_sample_jpg,
        .body_len = sizeof(s_sample_jpg),
    };
    mock_http_enqueue_reply(&s0);
    mock_http_enqueue_reply(&s1);

    char src_png[256];
    char out_sync[256];
    TEST_ASSERT(snprintf(src_png, sizeof(src_png), "%s/ds_src.png", claw_test_runner_root()) < (int)sizeof(src_png));
    TEST_ASSERT(snprintf(out_sync, sizeof(out_sync), "%s/ds_sync.jpg", claw_test_runner_root()) < (int)sizeof(out_sync));
    write_bytes_file(src_png, s_sample_png, sizeof(s_sample_png));

    char code[512];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('image_gen').generate({"
                         "image=[=[%s]=], prompt='ink wash', output_path=[=[%s]=], size='1024x1024'})",
                         src_png, out_sync) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/jpeg\"");
    assert_file_equals(out_sync, s_sample_jpg, sizeof(s_sample_jpg));

    TEST_ASSERT_EQUAL_UINT(2, mock_http_record_count());
    const mock_http_recorded_t *ds_rec0 = mock_http_record_at(0);
    TEST_ASSERT_EQUAL_STRING("https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation",
                             ds_rec0->url);
    TEST_ASSERT_EQUAL_STRING("Bearer ds-key-1", ds_rec0->auth_header);
    TEST_ASSERT_EQUAL_STRING("", ds_rec0->dashscope_async_header);
    TEST_ASSERT_EQUAL(ds_rec0->open_write_len, (int)ds_rec0->req_body_len);
    TEST_ASSERT_NOT_NULL(strstr((const char *)ds_rec0->req_body, "\"size\":\"1024*1024\""));
    TEST_ASSERT_NOT_NULL(strstr((const char *)ds_rec0->req_body, "data:image/png;base64,"));
    /* OSS image download must not receive DashScope credentials. */
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(1)->auth_header);

    /* 2) Asynchronous wanx2.1 polling (PENDING -> SUCCEEDED -> download) + FAILED error surfacing. */
    mock_http_reset();
    image_gen_config_t ds_async = ds_sync;
    ds_async.model = "wanx2.1-t2i-turbo";
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_gen_configure(s_module, &ds_async));

    static const char *const submit_resp = "{\"output\":{\"task_id\":\"task-abc_123\",\"task_status\":\"PENDING\"}}";
    static const char *const poll_running = "{\"output\":{\"task_id\":\"task-abc_123\",\"task_status\":\"RUNNING\"}}";
    static const char *const poll_done =
        "{\"output\":{\"task_id\":\"task-abc_123\",\"task_status\":\"SUCCEEDED\",\"results\":["
        "{\"actual_prompt\":\"enhanced mountain\",\"url\":\"https://oss.example.test/wanx.png\"}]}}";
    mock_http_reply_t a0 = {.status_code = 200, .body = (const uint8_t *)submit_resp, .body_len = strlen(submit_resp)};
    mock_http_reply_t a1 = {.status_code = 200, .body = (const uint8_t *)poll_running, .body_len = strlen(poll_running)};
    mock_http_reply_t a2 = {.status_code = 200, .body = (const uint8_t *)poll_done, .body_len = strlen(poll_done)};
    mock_http_reply_t a3 = {.status_code = 200, .body = s_sample_png, .body_len = sizeof(s_sample_png)};
    mock_http_enqueue_reply(&a0);
    mock_http_enqueue_reply(&a1);
    mock_http_enqueue_reply(&a2);
    mock_http_enqueue_reply(&a3);

    char out_async[256];
    TEST_ASSERT(snprintf(out_async, sizeof(out_async), "%s/ds_async.png", claw_test_runner_root()) < (int)sizeof(out_async));
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "local r = assert(require('image_gen').generate({"
                         "prompt='mountain', output_path=[=[%s]=], size='720x1280'}))\n"
                         "assert(r.revised_prompt == 'enhanced mountain')\n"
                         "return r",
                         out_async) < (int)sizeof(code));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"mime_type\":\"image/png\"");
    assert_file_equals(out_async, s_sample_png, sizeof(s_sample_png));

    TEST_ASSERT_EQUAL_UINT(4, mock_http_record_count());
    TEST_ASSERT_EQUAL_STRING("https://dashscope.aliyuncs.com/api/v1/services/aigc/text2image/image-synthesis",
                             mock_http_record_at(0)->url);
    TEST_ASSERT_EQUAL_STRING("enable", mock_http_record_at(0)->dashscope_async_header);
    TEST_ASSERT_EQUAL_STRING("https://dashscope.aliyuncs.com/api/v1/tasks/task-abc_123",
                             mock_http_record_at(1)->url);
    TEST_ASSERT_EQUAL_STRING("Bearer ds-key-1", mock_http_record_at(1)->auth_header);
    TEST_ASSERT_EQUAL_STRING("", mock_http_record_at(3)->auth_header);

    /* Failed async task reports provider_error with DashScope message. */
    mock_http_reset();
    static const char *const poll_failed =
        "{\"output\":{\"task_id\":\"task-abc_123\",\"task_status\":\"FAILED\",\"message\":\"prompt blocked\"}}";
    mock_http_reply_t f0 = {.status_code = 200, .body = (const uint8_t *)submit_resp, .body_len = strlen(submit_resp)};
    mock_http_reply_t f1 = {.status_code = 200, .body = (const uint8_t *)poll_failed, .body_len = strlen(poll_failed)};
    mock_http_enqueue_reply(&f0);
    mock_http_enqueue_reply(&f1);
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "prompt blocked");
}
