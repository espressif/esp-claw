/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "feishu_frame.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
static bool fail_allocation;
void *__wrap_malloc(size_t size)
{
    return fail_allocation ? NULL : __real_malloc(size);
}

void *__wrap_calloc(size_t n, size_t size)
{
    return fail_allocation ? NULL : __real_calloc(n, size);
}

static const uint8_t required[] = {8, 0, 16, 0, 24, 42, 32, 1};
static const uint8_t golden[] = {
    8,  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1, // uint64 max
    16, 0x81, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x10,          // 2^53 + 1
    24, 42,   32,   1,    42,   13,   10,   4,    't',  'y',  'p', 'e', 18,
    5,  'e',  'v',  'e',  'n',  't',  0x85, 2,    1,    2,    3,   4, // Unknown field 32, fixed32: retained in response
    66, 4,    'x',  0,    'y',  0xff,                                 // Binary payload
    74, 3,    'l',  'o',  'g',  50,   0,    58,   4,    'j',  's', 'o', 'n',
};
static claw_im_feishu_frame_handle_t decode(const uint8_t *data, size_t length)
{
    claw_im_feishu_frame_handle_t h = NULL;
    assert(claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        data, length
    }, &h) == ESP_OK);
    assert(h);
    return h;
}

static void invalid(const uint8_t *data, size_t length)
{
    claw_im_feishu_frame_handle_t h = (void *)1;
    assert(claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        data, length
    }, &h) != ESP_OK);
    assert(!h);
}

static void appended_invalid(const uint8_t *tail, size_t length)
{
    uint8_t *data = malloc(sizeof(required) + length);
    memcpy(data, required, sizeof(required));
    memcpy(data + sizeof(required), tail, length);
    invalid(data, sizeof(required) + length);
    free(data);
}

static void golden_test(void)
{
    uint8_t *input = malloc(sizeof(golden));
    memcpy(input, golden, sizeof(golden));
    claw_im_feishu_frame_handle_t h = decode(input, sizeof(golden));
    memset(input, 0, sizeof(golden));
    free(input); // The frame owns all strings and payload independently.
    claw_im_feishu_frame_info_t info;
    assert(claw_im_feishu_frame_get_info(h, &info) == ESP_OK);
    assert(info.sequence == UINT64_MAX && info.log_id == UINT64_C(9007199254740993));
    assert(info.service == 42 && info.method == 1 && info.payload_length == 4);
    assert(!memcmp(info.payload, "x\0y\xff", 4));
    char type[32];
    assert(claw_im_feishu_frame_get_header(h, "type", type, sizeof(type)) == ESP_OK && !strcmp(type, "event"));
    assert(claw_im_feishu_frame_get_header(h, "type", type, 5) == ESP_ERR_INVALID_SIZE && !type[0]);
    assert(claw_im_feishu_frame_get_header(h, "missing", type, sizeof(type)) == ESP_ERR_NOT_FOUND && !type[0]);
    uint8_t *response = NULL;
    size_t length = 0;
    static const uint8_t ack[] = "{\"code\":200}";
    assert(claw_im_feishu_frame_encode_response(h, ack, sizeof(ack) - 1, &response, &length) == ESP_OK);
    // The payload tag starts at 45; all other bytes must survive exactly.
    const size_t before = 45, after = 51;
    assert(golden[before] == 66 && golden[after] == 74);
    assert(length == sizeof(golden) - 4 + sizeof(ack) - 1);
    assert(!memcmp(response, golden, before));
    assert(response[before] == 66 && response[before + 1] == sizeof(ack) - 1);
    assert(!memcmp(response + before + 2, ack, sizeof(ack) - 1));
    assert(!memcmp(response + before + 2 + sizeof(ack) - 1, golden + after, sizeof(golden) - after));
    claw_im_feishu_frame_handle_t reply = decode(response, length);
    assert(claw_im_feishu_frame_get_info(reply, &info) == ESP_OK && info.sequence == UINT64_MAX);
    assert(info.payload_length == sizeof(ack) - 1 && !memcmp(info.payload, ack, sizeof(ack) - 1));
    claw_im_feishu_frame_delete(reply);
    free(response);
    fail_allocation = true;
    assert(claw_im_feishu_frame_encode_response(h, ack, sizeof(ack) - 1, &response, &length) == ESP_ERR_NO_MEM);
    assert(!response && !length);
    claw_im_feishu_frame_handle_t absent = (void *)1;
    assert(claw_im_feishu_frame_create(&(claw_im_feishu_frame_config_t) {
        golden, sizeof(golden)
    }, &absent) ==
    ESP_ERR_NO_MEM);
    assert(!absent);
    fail_allocation = false;
    claw_im_feishu_frame_delete(h);
}

static void malformed_test(void)
{
    invalid(NULL, 0);
    invalid(required, CLAW_IM_FEISHU_FRAME_BYTES + 1);
    for (size_t i = 0; i < sizeof(required); i++) {
        invalid(required, i);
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
        appended_invalid(cases[i].data, cases[i].length);
    }
    uint8_t signed_overflow[] = {8, 0, 16, 0, 24, 0x80, 0x80, 0x80, 0x80, 8, 32, 1};
    invalid(signed_overflow, sizeof(signed_overflow));
    uint8_t negative[] = {8, 0, 16, 0, 24, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1, 32, 1};
    claw_im_feishu_frame_handle_t h = decode(negative, sizeof(negative));
    claw_im_feishu_frame_info_t info;
    assert(claw_im_feishu_frame_get_info(h, &info) == ESP_OK && info.service == -1);
    claw_im_feishu_frame_delete(h);
    uint8_t headers[512];
    memcpy(headers, required, sizeof(required));
    size_t len = sizeof(required);
    for (int i = 0; i < 17; i++) {
        uint8_t header[] = {42, 6, 10, 1, (uint8_t)('a' + i), 18, 1, 'v'};
        memcpy(headers + len, header, sizeof(header));
        len += sizeof(header);
        if (i < 16) {
            h = decode(headers, len);
            claw_im_feishu_frame_delete(h);
        }
    }
    invalid(headers, len);
    headers[sizeof(required) + 8 + 4] = 'a';
    invalid(headers, sizeof(required) + 16); // Two headers with the same key.
    uint8_t too_long[40] = {42, 38, 10, 32};
    memset(too_long + 4, 'k', 32);
    too_long[36] = 18;
    too_long[37] = 2;
    too_long[38] = 'v';
    too_long[39] = 'v';
    appended_invalid(too_long, sizeof(too_long));
}

static void ping_and_limit_test(void)
{
    uint8_t *encoded = NULL;
    size_t length;
    assert(claw_im_feishu_frame_encode_ping(INT32_MAX, &encoded, &length) == ESP_OK);
    claw_im_feishu_frame_handle_t h = decode(encoded, length);
    claw_im_feishu_frame_info_t info;
    char type[8];
    assert(claw_im_feishu_frame_get_info(h, &info) == ESP_OK && info.service == INT32_MAX && info.method == 0);
    assert(!info.sequence && !info.log_id && !info.payload_length);
    assert(claw_im_feishu_frame_get_header(h, "type", type, sizeof(type)) == ESP_OK && !strcmp(type, "ping"));
    free(encoded);
    uint8_t *large = calloc(1, CLAW_IM_FEISHU_FRAME_BYTES);
    assert(claw_im_feishu_frame_encode_response(h, large, CLAW_IM_FEISHU_FRAME_BYTES, &encoded, &length) ==
           ESP_ERR_INVALID_SIZE);
    assert(!encoded && !length);
    assert(claw_im_feishu_frame_encode_response(h, large, 60000, &encoded, &length) == ESP_OK);
    claw_im_feishu_frame_handle_t big = decode(encoded, length);
    assert(claw_im_feishu_frame_get_info(big, &info) == ESP_OK && info.payload_length == 60000);
    free(encoded);
    free(large);
    claw_im_feishu_frame_delete(big);
    claw_im_feishu_frame_delete(h);
    assert(claw_im_feishu_frame_encode_ping(-1, &encoded, &length) == ESP_ERR_INVALID_ARG);
    fail_allocation = true;
    assert(claw_im_feishu_frame_encode_ping(1, &encoded, &length) == ESP_ERR_NO_MEM);
    fail_allocation = false;
}

static void mutations_test(void)
{
    // Deterministic malformed-wire corpus: accepted mutations must remain safely re-encodable.
    uint32_t rng = 7;
    for (unsigned i = 0; i < 20000; i++) {
        uint8_t data[sizeof(golden)];
        memcpy(data, golden, sizeof(data));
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
            assert(claw_im_feishu_frame_encode_response(h, NULL, 0, &reply, &length) == ESP_OK);
            claw_im_feishu_frame_handle_t decoded = decode(reply, length);
            claw_im_feishu_frame_delete(decoded);
            free(reply);
            claw_im_feishu_frame_delete(h);
        } else {
            assert(!h);
        }
    }
}

int main(void)
{
    golden_test();
    malformed_test();
    ping_and_limit_test();
    mutations_test();
    puts("Feishu frame tests passed");
}
