/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Protocol fields match larksuite/oapi-sdk-go ws/pbbp2.pb.go (pbbp2.proto).
#include "feishu_frame.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *data;
    size_t length;
} span_t;
typedef struct {
    span_t key, value;
} header_t;
typedef struct {
    const uint8_t *data;
    size_t length, offset;
} reader_t;
struct claw_im_feishu_frame_t {
    claw_im_feishu_frame_info_t info;
    header_t headers[CLAW_IM_FEISHU_FRAME_HEADERS];
    size_t header_count, length, payload_start, payload_end;
    uint8_t bytes[];
};
static bool varint(reader_t *r, uint64_t *out)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 10; i++) {
        if (r->offset == r->length) {
            return false;
        }
        uint8_t byte = r->data[r->offset++];
        if (i == 9 && byte > 1) {
            return false;
        }
        value |= (uint64_t)(byte & 127) << (i * 7);
        if (!(byte & 128)) {
            *out = value;
            return true;
        }
    }
    return false;
}

static bool bytes(reader_t *r, span_t *out)
{
    uint64_t length;
    if (!varint(r, &length) || length > r->length - r->offset) {
        return false;    // Compare before narrowing to size_t (ESP is 32-bit).
    }
    out->data = r->data + r->offset;
    out->length = (size_t)length;
    r->offset += out->length;
    return true;
}

static bool tag(reader_t *r, uint32_t *field, unsigned *wire)
{
    uint64_t value;
    if (!varint(r, &value) || !(value >> 3) || (value >> 3) > 0x1fffffff) {
        return false;
    }
    *field = (uint32_t)(value >> 3);
    *wire = value & 7;
    return true;
}

static bool skip(reader_t *r, unsigned wire)
{
    uint64_t value;
    span_t ignored;
    size_t length;
    switch (wire) {
    case 0:
        return varint(r, &value);
    case 2:
        return bytes(r, &ignored);
    case 1:
        length = 8;
        break;
    case 5:
        length = 4;
        break;
    default:
        return false; // Groups are not part of this protocol.
    }
    if (length > r->length - r->offset) {
        return false;
    }
    r->offset += length;
    return true;
}

static bool string_valid(span_t s, size_t maximum)
{
    if (s.length > maximum) {
        return false;
    }
    for (size_t i = 0; i < s.length;) {
        uint8_t c = s.data[i++];
        if (!c) {
            return false;
        }
        if (c < 128) {
            continue;
        }
        unsigned count;
        uint32_t value, minimum;
        if (c >= 0xc2 && c <= 0xdf) {
            count = 1;
            value = c & 31;
            minimum = 0x80;
        } else if (c >= 0xe0 && c <= 0xef) {
            count = 2;
            value = c & 15;
            minimum = 0x800;
        } else if (c >= 0xf0 && c <= 0xf4) {
            count = 3;
            value = c & 7;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (count > s.length - i) {
            return false;
        }
        while (count--) {
            c = s.data[i++];
            if ((c & 0xc0) != 0x80) {
                return false;
            }
            value = (value << 6) | (c & 63);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
            return false;
        }
    }
    return true;
}

static bool parse_header(span_t input, header_t *h)
{
    reader_t r = {.data = input.data, .length = input.length};
    unsigned seen = 0;
    while (r.offset < r.length) {
        uint32_t field;
        unsigned wire;
        if (!tag(&r, &field, &wire)) {
            return false;
        }
        if (field == 1 || field == 2) {
            span_t *dest = field == 1 ? &h->key : &h->value;
            size_t maximum = field == 1 ? CLAW_IM_FEISHU_HEADER_KEY_BYTES - 1 : CLAW_IM_FEISHU_HEADER_VALUE_BYTES - 1;
            if (wire != 2 || (seen & (1u << field)) || !bytes(&r, dest) || !string_valid(*dest, maximum)) {
                return false;
            }
            seen |= 1u << field;
        } else if (!skip(&r, wire)) {
            return false;
        }
    }
    return seen == 6 && h->key.length;
}

static bool parse(claw_im_feishu_frame_handle_t h)
{
    reader_t r = {.data = h->bytes, .length = h->length};
    unsigned seen = 0;
    while (r.offset < r.length) {
        size_t start = r.offset;
        uint32_t field;
        unsigned wire;
        uint64_t value;
        span_t s;
        if (!tag(&r, &field, &wire)) {
            return false;
        }
        if (field <= 9 && field != 5) {
            if (seen & (1u << field)) {
                return false;
            }
            seen |= 1u << field;
        }
        if (field <= 4) {
            if (wire != 0 || !varint(&r, &value)) {
                return false;
            }
            if (field == 1) {
                h->info.sequence = value;
            } else if (field == 2) {
                h->info.log_id = value;
            } else {
                // int32 uses sign-extended int64 varints for negative values.
                if (value > INT32_MAX && value < UINT64_MAX - INT32_MAX) {
                    return false;
                }
                int32_t signed_value = value <= INT32_MAX ? (int32_t)value : -1 - (int32_t)(UINT64_MAX - value);
                if (field == 3) {
                    h->info.service = signed_value;
                } else {
                    h->info.method = signed_value;
                }
            }
        } else if (field == 5) {
            if (wire != 2 || !bytes(&r, &s) || h->header_count == CLAW_IM_FEISHU_FRAME_HEADERS ||
                    !parse_header(s, &h->headers[h->header_count])) {
                return false;
            }
            span_t key = h->headers[h->header_count].key;
            for (size_t i = 0; i < h->header_count; i++) {
                if (key.length == h->headers[i].key.length && !memcmp(key.data, h->headers[i].key.data, key.length)) {
                    return false;
                }
            }
            h->header_count++;
        } else if (field <= 9) {
            if (wire != 2 || !bytes(&r, &s)) {
                return false;
            }
            if (field == 8) {
                h->info.payload = s.data;
                h->info.payload_length = s.length;
                h->payload_start = start;
                h->payload_end = r.offset;
            } else if (!string_valid(s, 256)) {
                return false;
            }
        } else if (!skip(&r, wire)) {
            return false;
        }
    }
    return (seen & 30) == 30; // All four proto2 required fields.
}

esp_err_t claw_im_feishu_frame_create(const claw_im_feishu_frame_config_t *c, claw_im_feishu_frame_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!c || !c->data || !c->length) {
        return ESP_ERR_INVALID_ARG;
    }
    if (c->length > CLAW_IM_FEISHU_FRAME_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    claw_im_feishu_frame_handle_t h = calloc(1, sizeof(*h) + c->length);
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->length = c->length;
    memcpy(h->bytes, c->data, c->length);
    if (!parse(h)) {
        free(h);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_feishu_frame_delete(claw_im_feishu_frame_handle_t h)
{
    free(h);
    return ESP_OK;
}

esp_err_t claw_im_feishu_frame_get_info(claw_im_feishu_frame_handle_t h, claw_im_feishu_frame_info_t *out)
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = h->info;
    return ESP_OK;
}

esp_err_t claw_im_feishu_frame_get_header(claw_im_feishu_frame_handle_t h, const char *key, char *out, size_t size)
{
    if (!h || !key || !out || !size) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = 0;
    size_t length = strlen(key);
    for (size_t i = 0; i < h->header_count; i++) {
        header_t *header = &h->headers[i];
        if (length != header->key.length || memcmp(key, header->key.data, length)) {
            continue;
        }
        if (header->value.length >= size) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(out, header->value.data, header->value.length);
        out[header->value.length] = 0;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

static size_t varint_size(uint64_t value)
{
    size_t size = 1;
    while (value >= 128) {
        size++;
        value >>= 7;
    }
    return size;
}

static size_t write_varint(uint8_t *out, uint64_t value)
{
    size_t size = 0;
    do {
        uint8_t c = value & 127;
        value >>= 7;
        out[size++] = c | (value ? 128 : 0);
    } while (value);
    return size;
}

esp_err_t claw_im_feishu_frame_encode_response(claw_im_feishu_frame_handle_t h, const uint8_t *payload, size_t length,
                                               uint8_t **out, size_t *out_length)
{
    if (!out || !out_length) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *out_length = 0;
    if (!h || (!payload && length)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (length > CLAW_IM_FEISHU_FRAME_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t prefix = h->payload_start, suffix = h->length - h->payload_end;
    size_t total = prefix + suffix + 1 + varint_size(length) + length;
    if (total > CLAW_IM_FEISHU_FRAME_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *result = malloc(total);
    if (!result) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(result, h->bytes, prefix);
    size_t pos = prefix;
    result[pos++] = (8 << 3) | 2;
    pos += write_varint(result + pos, length);
    if (length) {
        memcpy(result + pos, payload, length);
    }
    pos += length;
    memcpy(result + pos, h->bytes + h->payload_end, suffix);
    *out = result;
    *out_length = total;
    return ESP_OK;
}

esp_err_t claw_im_feishu_frame_encode_ping(int32_t service, uint8_t **out, size_t *out_length)
{
    if (!out || !out_length) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *out_length = 0;
    if (service < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    static const uint8_t header[] = {0x20, 0, 0x2a, 12, 10, 4, 't', 'y', 'p', 'e', 18, 4, 'p', 'i', 'n', 'g'};
    size_t length = 5 + varint_size((uint32_t)service) + sizeof(header);
    uint8_t *result = malloc(length);
    if (!result) {
        return ESP_ERR_NO_MEM;
    }
    result[0] = 8;
    result[1] = 0;
    result[2] = 16;
    result[3] = 0;
    result[4] = 24;
    size_t pos = 5 + write_varint(result + 5, (uint32_t)service);
    memcpy(result + pos, header, sizeof(header));
    *out = result;
    *out_length = length;
    return ESP_OK;
}
