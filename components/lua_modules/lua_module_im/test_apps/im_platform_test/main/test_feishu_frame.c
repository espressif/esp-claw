/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "feishu_frame.h"
#include "im_platform_mock.h"
#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t s_required[] = {8, 0, 16, 0, 24, 42, 32, 1};
static const uint8_t s_golden[] = {
    8,  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1, /* uint64 max */
    16, 0x81, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x10,          /* 2^53 + 1 */
    24, 42,   32,   1,    42,   13,   10,   4,    't',  'y',  'p', 'e', 18,
    5,  'e',  'v',  'e',  'n',  't',  0x85, 2,    1,    2,    3,   4, /* Unknown field 32, fixed32 */
    66, 4,    'x',  0,    'y',  0xff,                                 /* Binary payload */
    74, 3,    'l',  'o',  'g',  50,   0,    58,   4,    'j',  's', 'o', 'n',
};

static claw_im_feishu_frame_handle_t decode_frame(const uint8_t *data, size_t length)
{
    claw_im_feishu_frame_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        data, length
    }, &h));
    TEST_ASSERT_NOT_NULL(h);
    return h;
}

static void expect_invalid_frame(const uint8_t *data, size_t length)
{
    claw_im_feishu_frame_handle_t h = (void *)1;
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        data, length
    }, &h));
    TEST_ASSERT_NULL(h);
}

static void expect_appended_invalid(const uint8_t *tail, size_t length)
{
    uint8_t *data = malloc(sizeof(s_required) + length);
    TEST_ASSERT_NOT_NULL(data);
    memcpy(data, s_required, sizeof(s_required));
    memcpy(data + sizeof(s_required), tail, length);
    expect_invalid_frame(data, sizeof(s_required) + length);
    free(data);
}

static void golden_test(void)
{
    uint8_t *input = malloc(sizeof(s_golden));
    TEST_ASSERT_NOT_NULL(input);
    memcpy(input, s_golden, sizeof(s_golden));
    claw_im_feishu_frame_handle_t h = decode_frame(input, sizeof(s_golden));
    memset(input, 0, sizeof(s_golden));
    free(input); /* The frame owns all strings and payload independently. */

    claw_im_feishu_frame_info_t info;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(h, &info));
    TEST_ASSERT_TRUE(info.sequence == UINT64_MAX && info.log_id == UINT64_C(9007199254740993));
    TEST_ASSERT_TRUE(info.service == 42 && info.method == 1 && info.payload_length == 4);
    TEST_ASSERT_EQUAL_MEMORY("x\0y\xff", info.payload, 4);

    char type[32];
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_header(h, "type", type, sizeof(type)));
    TEST_ASSERT_EQUAL_STRING("event", type);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_feishu_frame_get_header(h, "type", type, 5));
    TEST_ASSERT_EQUAL('\0', type[0]);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_feishu_frame_get_header(h, "missing", type, sizeof(type)));
    TEST_ASSERT_EQUAL('\0', type[0]);

    uint8_t *response = NULL;
    size_t length = 0;
    static const uint8_t ack[] = "{\"code\":200}";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_encode_response(h, ack, sizeof(ack) - 1, &response, &length));
    /* The payload tag starts at 45; all other bytes must survive exactly. */
    const size_t before = 45;
    const size_t after = 51;
    TEST_ASSERT_TRUE(s_golden[before] == 66 && s_golden[after] == 74);
    TEST_ASSERT_EQUAL(sizeof(s_golden) - 4 + sizeof(ack) - 1, length);
    TEST_ASSERT_EQUAL_MEMORY(s_golden, response, before);
    TEST_ASSERT_TRUE(response[before] == 66 && response[before + 1] == sizeof(ack) - 1);
    TEST_ASSERT_EQUAL_MEMORY(ack, response + before + 2, sizeof(ack) - 1);
    TEST_ASSERT_EQUAL_MEMORY(s_golden + after, response + before + 2 + sizeof(ack) - 1, sizeof(s_golden) - after);

    claw_im_feishu_frame_handle_t reply = decode_frame(response, length);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(reply, &info));
    TEST_ASSERT_TRUE(info.sequence == UINT64_MAX);
    TEST_ASSERT_EQUAL(sizeof(ack) - 1, info.payload_length);
    TEST_ASSERT_EQUAL_MEMORY(ack, info.payload, sizeof(ack) - 1);
    claw_im_feishu_frame_delete(reply);
    free(response);

    im_mock_alloc_set_budget(0);
    esp_err_t fail_resp = claw_im_feishu_frame_encode_response(h, ack, sizeof(ack) - 1, &response, &length);
    im_mock_alloc_set_budget(-1);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, fail_resp);
    TEST_ASSERT_NULL(response);
    TEST_ASSERT_EQUAL(0, length);

    im_mock_alloc_set_budget(0);
    claw_im_feishu_frame_handle_t absent = (void *)1;
    esp_err_t fail_create = claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        s_golden, sizeof(s_golden)
    }, &absent);
    im_mock_alloc_set_budget(-1);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, fail_create);
    TEST_ASSERT_NULL(absent);

    claw_im_feishu_frame_delete(h);
}

static void malformed_test(void)
{
    expect_invalid_frame(NULL, 0);
    expect_invalid_frame(s_required, CLAW_IM_FEISHU_FRAME_BYTES + 1);
    for (size_t i = 0; i < sizeof(s_required); i++) {
        expect_invalid_frame(s_required, i);
    }

    static const uint8_t zero_tag[] = {0};
    static const uint8_t overflow[] = {66, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2};
    static const uint8_t size32[] = {66, 0x80, 0x80, 0x80, 0x80, 0x10};
    static const uint8_t huge_size[] = {66, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1};
    static const uint8_t duplicate[] = {8, 3};
    static const uint8_t header_missing[] = {42, 3, 10, 1, 'a'};
    static const uint8_t header_nul[] = {42, 6, 10, 1, 0, 18, 1, 'v'};
    static const uint8_t header_utf8[] = {42, 7, 10, 1, 'k', 18, 2, 0xc0, 0xaf};
    static const uint8_t header_duplicate[] = {42, 9, 10, 1, 'k', 18, 1, 'v', 18, 1, 'b'};
    static const uint8_t header_bad_wire[] = {42, 2, 8, 0};
    static const uint8_t metadata_nul[] = {74, 1, 0};
    static const uint8_t group[] = {0x53};
    static const uint8_t too_large_field[] = {0x80, 0x80, 0x80, 0x80, 0x10, 0};
    const struct {
        const uint8_t *data;
        size_t length;
    } cases[] = {
        {zero_tag, sizeof(zero_tag)},
        {overflow, sizeof(overflow)},
        {size32, sizeof(size32)},
        {huge_size, sizeof(huge_size)},
        {duplicate, sizeof(duplicate)},
        {header_missing, sizeof(header_missing)},
        {header_nul, sizeof(header_nul)},
        {header_utf8, sizeof(header_utf8)},
        {header_duplicate, sizeof(header_duplicate)},
        {header_bad_wire, sizeof(header_bad_wire)},
        {metadata_nul, sizeof(metadata_nul)},
        {group, sizeof(group)},
        {too_large_field, sizeof(too_large_field)},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        expect_appended_invalid(cases[i].data, cases[i].length);
    }

    uint8_t signed_overflow[] = {8, 0, 16, 0, 24, 0x80, 0x80, 0x80, 0x80, 8, 32, 1};
    expect_invalid_frame(signed_overflow, sizeof(signed_overflow));

    uint8_t negative[] = {8, 0, 16, 0, 24, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1, 32, 1};
    claw_im_feishu_frame_handle_t h = decode_frame(negative, sizeof(negative));
    claw_im_feishu_frame_info_t info;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(h, &info));
    TEST_ASSERT_EQUAL(-1, info.service);
    claw_im_feishu_frame_delete(h);

    uint8_t headers[512];
    memcpy(headers, s_required, sizeof(s_required));
    size_t len = sizeof(s_required);
    for (int i = 0; i < 17; i++) {
        uint8_t header[] = {42, 6, 10, 1, (uint8_t)('a' + i), 18, 1, 'v'};
        memcpy(headers + len, header, sizeof(header));
        len += sizeof(header);
        if (i < 16) {
            h = decode_frame(headers, len);
            claw_im_feishu_frame_delete(h);
        }
    }
    expect_invalid_frame(headers, len);
    headers[sizeof(s_required) + 8 + 4] = 'a';
    expect_invalid_frame(headers, sizeof(s_required) + 16); /* Two headers with the same key. */

    uint8_t too_long[40] = {42, 38, 10, 32};
    memset(too_long + 4, 'k', 32);
    too_long[36] = 18;
    too_long[37] = 2;
    too_long[38] = 'v';
    too_long[39] = 'v';
    expect_appended_invalid(too_long, sizeof(too_long));
}

static void ping_and_limit_test(void)
{
    uint8_t *encoded = NULL;
    size_t length = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_encode_ping(INT32_MAX, &encoded, &length));
    claw_im_feishu_frame_handle_t h = decode_frame(encoded, length);
    claw_im_feishu_frame_info_t info;
    char type[8];
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(h, &info));
    TEST_ASSERT_EQUAL(INT32_MAX, info.service);
    TEST_ASSERT_EQUAL(0, info.method);
    TEST_ASSERT_TRUE(!info.sequence && !info.log_id && !info.payload_length);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_header(h, "type", type, sizeof(type)));
    TEST_ASSERT_EQUAL_STRING("ping", type);
    free(encoded);

    uint8_t *large = calloc(1, CLAW_IM_FEISHU_FRAME_BYTES);
    TEST_ASSERT_NOT_NULL(large);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      claw_im_feishu_frame_encode_response(h, large, CLAW_IM_FEISHU_FRAME_BYTES, &encoded, &length));
    TEST_ASSERT_TRUE(!encoded && !length);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_encode_response(h, large, 60000, &encoded, &length));
    claw_im_feishu_frame_handle_t big = decode_frame(encoded, length);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_get_info(big, &info));
    TEST_ASSERT_EQUAL(60000, info.payload_length);
    free(encoded);
    free(large);
    claw_im_feishu_frame_delete(big);
    claw_im_feishu_frame_delete(h);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_feishu_frame_encode_ping(-1, &encoded, &length));
    im_mock_alloc_set_budget(0);
    esp_err_t ping_err = claw_im_feishu_frame_encode_ping(1, &encoded, &length);
    im_mock_alloc_set_budget(-1);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, ping_err);
}

static void mutations_test(void)
{
    /* Deterministic malformed-wire corpus: accepted mutations must remain safely re-encodable. */
    uint32_t rng = 7;
    for (unsigned i = 0; i < 20000; i++) {
        uint8_t data[sizeof(s_golden)];
        memcpy(data, s_golden, sizeof(data));
        for (unsigned j = 0; j < 1 + i % 8; j++) {
            rng = rng * 1664525 + 1013904223;
            data[rng % sizeof(data)] ^= (uint8_t)(rng >> 24);
        }
        claw_im_feishu_frame_handle_t h = NULL;
        esp_err_t err = claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
            data, sizeof(data)
        }, &h);
        if (err == ESP_OK) {
            uint8_t *reply = NULL;
            size_t length = 0;
            TEST_ASSERT_EQUAL(ESP_OK, claw_im_feishu_frame_encode_response(h, NULL, 0, &reply, &length));
            claw_im_feishu_frame_handle_t decoded = decode_frame(reply, length);
            claw_im_feishu_frame_delete(decoded);
            free(reply);
            claw_im_feishu_frame_delete(h);
        } else {
            TEST_ASSERT_NULL(h);
        }
    }
}

TEST_CASE("feishu frame decode, encode and malformed mutations", "[im_platform][feishu_frame]")
{
    golden_test();
    malformed_test();
    ping_and_limit_test();
    mutations_test();
}
