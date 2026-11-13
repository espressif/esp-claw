// Bound parser depth and node count before cJSON allocates its tree.
#include "claw_json.h"
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#define CLAW_JSON_MAX_DEPTH 16
#define CLAW_JSON_MAX_TOKENS 4096

bool claw_json_utf8_valid(const char *text, size_t length)
{
    if (!text && length) return false;
    const unsigned char *p = (const unsigned char *)text;
    size_t i = 0;
    while (i < length) {
        unsigned char lead = p[i++];
        if (lead < 0x80)
            continue;
        unsigned count;
        uint32_t code;
        uint32_t minimum;
        if (lead >= 0xc2 && lead <= 0xdf) {
            count = 1;
            code = lead & 0x1f;
            minimum = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            count = 2;
            code = lead & 0x0f;
            minimum = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            count = 3;
            code = lead & 7;
            minimum = 0x10000;
        } else
            return false;
        if (length - i < count)
            return false;
        while (count--) {
            unsigned char next = p[i++];
            if ((next & 0xc0) != 0x80)
                return false;
            code = (code << 6) | (next & 0x3f);
        }
        if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
            return false;
    }
    return true;
}

cJSON *claw_json_parse_bounded(const char *text, size_t length, size_t max_bytes)
{
    if (!text || !length || length > max_bytes || memchr(text, 0, length) || !claw_json_utf8_valid(text, length))
        return NULL;
    unsigned depth = 0, tokens = 0;
    bool quoted = false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (quoted && c < 0x20)
            return NULL;
        if (quoted && c == '\\' && i + 1 < length) {
            if (length - i >= 6 && !memcmp(text + i + 1, "u0000", 5))
                return NULL;
            ++i;
        } else if (c == '"')
            quoted = !quoted;
        else if (!quoted) {
            if (c == '[' || c == '{') {
                if (++depth > CLAW_JSON_MAX_DEPTH || ++tokens > CLAW_JSON_MAX_TOKENS)
                    return NULL;
            } else if (c == ']' || c == '}') {
                if (!depth)
                    return NULL;
                --depth;
            } else if (c == ':' || c == ',') {
                if (++tokens > CLAW_JSON_MAX_TOKENS)
                    return NULL;
            }
        }
    }
    if (quoted || depth)
        return NULL;
    const char *end = NULL;
    cJSON *value = cJSON_ParseWithLengthOpts(text, length, &end, false);
    if (!value || !end) {
        cJSON_Delete(value);
        return NULL;
    }
    while ((size_t)(end - text) < length && (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t'))
        ++end;
    if ((size_t)(end - text) != length) {
        cJSON_Delete(value);
        return NULL;
    }
    return value;
}
