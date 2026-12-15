/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// JSON encoding streams directly from Lua; decoding preserves null and shape.
#include "claw_lua_value.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"

#define VALUE_MAX_DEPTH 64
#define VALUE_MAX_SAFE_INTEGER 9007199254740991.0
#define VALUE_MAX_ENCODE_BYTES (256 * 1024)
#define VALUE_TOSTRING_MAX 1024
#define VALUE_ARRAY_MT "claw.json.array"
#define VALUE_OBJECT_MT "claw.json.object"
#define VALUE_GUARD_MT "claw.json.guard"

// Immutable address used solely as the null identity; no runtime state.
static const char s_null;

void claw_lua_value_push_uint64(lua_State *L, uint64_t value)
{
    if (value <= (uint64_t)LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        char decimal[21];
        snprintf(decimal, sizeof(decimal), "%" PRIu64, value);
        lua_pushstring(L, decimal);
    }
}

typedef struct {
    char *buffer;
    size_t length;
    size_t capacity;
} value_guard_t;

typedef struct {
    claw_lua_value_write_fn write;
    void *ctx;
} value_writer_t;

static bool value_utf8_valid(const char *text, size_t length)
{
    const unsigned char *p = (const unsigned char *)text;
    size_t i = 0;
    while (i < length) {
        unsigned char lead = p[i++];
        if (lead < 0x80) {
            continue;
        }
        unsigned count;
        uint32_t code;
        uint32_t minimum;
        if (lead >= 0xc2 && lead <= 0xdf) {
            count = 1; code = lead & 0x1f; minimum = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            count = 2; code = lead & 0x0f; minimum = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            count = 3; code = lead & 7; minimum = 0x10000;
        } else {
            return false;
        }
        if (length - i < count) {
            return false;
        }
        while (count--) {
            unsigned char next = p[i++];
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            code = (code << 6) | (next & 0x3f);
        }
        if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
            return false;
        }
    }
    return true;
}

static int value_guard_gc(lua_State *L)
{
    value_guard_t *guard = luaL_checkudata(L, 1, VALUE_GUARD_MT);
    free(guard->buffer);
    guard->buffer = NULL;
    return 0;
}

static value_guard_t *value_guard_create(lua_State *L)
{
    if (luaL_newmetatable(L, VALUE_GUARD_MT)) {
        lua_pushcfunction(L, value_guard_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_pop(L, 1);
    value_guard_t *guard = lua_newuserdatauv(L, sizeof(*guard), 0);
    memset(guard, 0, sizeof(*guard));
    luaL_setmetatable(L, VALUE_GUARD_MT);
    return guard;
}

static bool value_has_tag(lua_State *L, int index, const char *name)
{
    if (!lua_getmetatable(L, index)) {
        return false;
    }
    luaL_getmetatable(L, name);
    bool equal = lua_rawequal(L, -1, -2);
    lua_pop(L, 2);
    return equal;
}

static int value_tostring(lua_State *L);

static void value_set_tag(lua_State *L, const char *name)
{
    if (luaL_newmetatable(L, name)) {
        lua_pushstring(L, name);
        lua_setfield(L, -2, "__metatable");
        lua_pushcfunction(L, value_tostring);
        lua_setfield(L, -2, "__tostring");
    }
    lua_setmetatable(L, -2);
}

static claw_lua_value_error_t value_emit(value_writer_t *writer, const char *s, size_t n)
{
    return writer->write(writer->ctx, s, n) ? CLAW_LUA_VALUE_OK : CLAW_LUA_VALUE_WRITE;
}

static claw_lua_value_error_t value_write_string(value_writer_t *writer, const char *s, size_t n)
{
    if (!value_utf8_valid(s, n)) {
        return CLAW_LUA_VALUE_UTF8;
    }
    if (value_emit(writer, "\"", 1)) {
        return CLAW_LUA_VALUE_WRITE;
    }
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') {
            continue;
        }
        if (i > start && value_emit(writer, s + start, i - start)) {
            return CLAW_LUA_VALUE_WRITE;
        }
        char escaped[7] = {'\\'};
        size_t length = 2;
        switch (c) {
        case '"': case '\\': escaped[1] = (char)c; break;
        case '\n': escaped[1] = 'n'; break;
        case '\r': escaped[1] = 'r'; break;
        case '\t': escaped[1] = 't'; break;
        case '\b': escaped[1] = 'b'; break;
        case '\f': escaped[1] = 'f'; break;
        default: snprintf(escaped, sizeof(escaped), "\\u%04x", c); length = 6; break;
        }
        if (value_emit(writer, escaped, length)) {
            return CLAW_LUA_VALUE_WRITE;
        }
        start = i + 1;
    }
    if (n > start && value_emit(writer, s + start, n - start)) {
        return CLAW_LUA_VALUE_WRITE;
    }
    return value_emit(writer, "\"", 1);
}

static claw_lua_value_error_t value_write(lua_State *L, int index, unsigned depth, value_writer_t *writer);

static claw_lua_value_error_t value_write_table(lua_State *L, int index, unsigned depth, value_writer_t *writer)
{
    bool tagged_array = value_has_tag(L, index, VALUE_ARRAY_MT);
    bool tagged_object = value_has_tag(L, index, VALUE_OBJECT_MT);
    bool integers = true, strings = true;
    size_t count = 0;
    lua_Integer maximum = 0;
    lua_pushnil(L);
    while (lua_next(L, index)) {
        bool integer = lua_isinteger(L, -2) && lua_tointeger(L, -2) > 0;
        integers = integers && integer;
        strings = strings && lua_type(L, -2) == LUA_TSTRING;
        if (integer && lua_tointeger(L, -2) > maximum) {
            maximum = lua_tointeger(L, -2);
        }
        ++count;
        lua_pop(L, 1);
    }
    bool array = tagged_array || (!tagged_object && count && integers);
    if ((array && (!integers || (uint64_t)maximum != count)) || (!array && !strings)) {
        return CLAW_LUA_VALUE_TYPE;
    }
    claw_lua_value_error_t err = value_emit(writer, array ? "[" : "{", 1);
    if (err) {
        return err;
    }
    if (array) {
        for (size_t i = 1; i <= count; ++i) {
            if (i > 1 && (err = value_emit(writer, ",", 1))) {
                return err;
            }
            lua_rawgeti(L, index, (lua_Integer)i);
            err = value_write(L, -1, depth + 1, writer);
            lua_pop(L, 1);
            if (err) {
                return err;
            }
        }
    } else {
        bool first = true;
        lua_pushnil(L);
        while (lua_next(L, index)) {
            size_t length;
            const char *key = lua_tolstring(L, -2, &length);
            if (!first) {
                err = value_emit(writer, ",", 1);
            }
            if (!err) {
                err = value_write_string(writer, key, length);
            }
            if (!err) {
                err = value_emit(writer, ":", 1);
            }
            if (!err) {
                err = value_write(L, -1, depth + 1, writer);
            }
            if (err) {
                lua_pop(L, 2);
                return err;
            }
            lua_pop(L, 1);
            first = false;
        }
    }
    return value_emit(writer, array ? "]" : "}", 1);
}

static claw_lua_value_error_t value_write(lua_State *L, int index, unsigned depth, value_writer_t *writer)
{
    if (depth > VALUE_MAX_DEPTH || !lua_checkstack(L, 6)) {
        return CLAW_LUA_VALUE_DEPTH;
    }
    index = lua_absindex(L, index);
    if (lua_isnil(L, index) || (lua_islightuserdata(L, index) && lua_touserdata(L, index) == &s_null)) {
        return value_emit(writer, "null", 4);
    }
    switch (lua_type(L, index)) {
    case LUA_TBOOLEAN:
        return lua_toboolean(L, index) ? value_emit(writer, "true", 4) : value_emit(writer, "false", 5);
    case LUA_TNUMBER: {
        char number[48];
        int length;
        if (lua_isinteger(L, index)) {
            lua_Integer value = lua_tointeger(L, index);
            if ((double)value > VALUE_MAX_SAFE_INTEGER || (double)value < -VALUE_MAX_SAFE_INTEGER) {
                return CLAW_LUA_VALUE_NUMBER;
            }
            length = snprintf(number, sizeof(number), "%lld", (long long)value);
        } else {
            double value = lua_tonumber(L, index);
            if (!isfinite(value)) {
                return CLAW_LUA_VALUE_NUMBER;
            }
            length = snprintf(number, sizeof(number), "%.17g", value);
        }
        if (length < 0 || (size_t)length >= sizeof(number)) {
            return CLAW_LUA_VALUE_NUMBER;
        }
        return value_emit(writer, number, (size_t)length);
    }
    case LUA_TSTRING: {
        size_t length;
        const char *text = lua_tolstring(L, index, &length);
        return value_write_string(writer, text, length);
    }
    case LUA_TTABLE:
        return value_write_table(L, index, depth, writer);
    default:
        return CLAW_LUA_VALUE_TYPE;
    }
}

claw_lua_value_error_t claw_lua_json_write(lua_State *L, int index, claw_lua_value_write_fn write, void *ctx)
{
    if (!write) {
        return CLAW_LUA_VALUE_WRITE;
    }
    value_writer_t writer = {.write = write, .ctx = ctx};
    return value_write(L, index, 0, &writer);
}

typedef struct {
    char data[VALUE_TOSTRING_MAX];
    size_t length;
    bool truncated;
} value_preview_t;

static bool value_preview_write(void *ctx, const char *data, size_t length)
{
    value_preview_t *preview = ctx;
    size_t remaining = VALUE_TOSTRING_MAX - preview->length;
    if (length > remaining) {
        if (remaining) {
            memcpy(preview->data + preview->length, data, remaining);
            preview->length += remaining;
        }
        preview->truncated = true;
        return false;
    }
    memcpy(preview->data + preview->length, data, length);
    preview->length += length;
    return true;
}

static size_t value_utf8_prefix(const char *s, size_t limit)
{
    size_t i = 0;
    while (i < limit) {
        unsigned char c = (unsigned char)s[i];
        size_t step = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : 4;
        if (i + step > limit) {
            break;
        }
        i += step;
    }
    return i;
}

// Render JSON-tagged tables as bounded JSON when printed; fall back to pointer text if mutated with non-JSON values.
static int value_tostring(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    value_preview_t *preview = lua_newuserdatauv(L, sizeof(*preview), 0);
    preview->length = 0;
    preview->truncated = false;
    claw_lua_value_error_t err = claw_lua_json_write(L, 1, value_preview_write, preview);
    if (err == CLAW_LUA_VALUE_OK) {
        lua_pushlstring(L, preview->data, preview->length);
        return 1;
    }
    if (preview->truncated) {
        size_t kept = value_utf8_prefix(preview->data, preview->length);
        lua_pushlstring(L, preview->data, kept);
        lua_pushliteral(L, "...");
        lua_concat(L, 2);
        return 1;
    }
    lua_pushfstring(L, "%s: %p", value_has_tag(L, 1, VALUE_ARRAY_MT) ? VALUE_ARRAY_MT : VALUE_OBJECT_MT, lua_topointer(L, 1));
    return 1;
}

const char *claw_lua_value_error_name(claw_lua_value_error_t error)
{
    switch (error) {
    case CLAW_LUA_VALUE_OK: return "ok";
    case CLAW_LUA_VALUE_TYPE: return "unsupported type or sparse/mixed table";
    case CLAW_LUA_VALUE_DEPTH: return "cyclic or excessively deep value";
    case CLAW_LUA_VALUE_NUMBER: return "number cannot be represented safely; use a string for IDs";
    case CLAW_LUA_VALUE_UTF8: return "invalid UTF-8; use a file for binary data";
    case CLAW_LUA_VALUE_WRITE: return "result exceeds budget or output allocation/write failed";
    }
    return "invalid value";
}

static bool value_buffer_write(void *ctx, const char *data, size_t length)
{
    value_guard_t *guard = ctx;
    if (length > VALUE_MAX_ENCODE_BYTES - guard->length) {
        return false;
    }
    size_t needed = guard->length + length;
    if (needed > guard->capacity) {
        size_t capacity = guard->capacity ? guard->capacity * 2 : 256;
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > VALUE_MAX_ENCODE_BYTES) {
            capacity = VALUE_MAX_ENCODE_BYTES;
        }
        char *buffer = realloc(guard->buffer, capacity);
        if (!buffer) {
            return false;
        }
        guard->buffer = buffer;
        guard->capacity = capacity;
    }
    if (length) {
        memcpy(guard->buffer + guard->length, data, length);
    }
    guard->length = needed;
    return true;
}

claw_lua_value_error_t claw_lua_json_quote(const char *text, size_t length, char **out_json)
{
    *out_json = NULL;
    value_guard_t buffer = {0};
    value_writer_t writer = {.write = value_buffer_write, .ctx = &buffer};
    claw_lua_value_error_t err = value_write_string(&writer, text, length);
    if (!err) {
        char *terminated = realloc(buffer.buffer, buffer.length + 1);
        if (terminated) {
            terminated[buffer.length] = '\0';
            *out_json = terminated;
            return CLAW_LUA_VALUE_OK;
        }
        err = CLAW_LUA_VALUE_WRITE;
    }
    free(buffer.buffer);
    return err;
}

int claw_lua_json_encode(lua_State *L)
{
    luaL_checkany(L, 1);
    value_guard_t *guard = value_guard_create(L);
    claw_lua_value_error_t err = claw_lua_json_write(L, 1, value_buffer_write, guard);
    if (err) {
        return luaL_error(L, "json.encode: %s", claw_lua_value_error_name(err));
    }
    lua_pushlstring(L, guard->buffer, guard->length);
    free(guard->buffer);
    guard->buffer = NULL;
    return 1;
}

typedef struct {
    lua_State *L;
    const char *text;
    size_t length;
    size_t offset;
} value_parser_t;

static void value_skip_space(value_parser_t *parser)
{
    while (parser->offset < parser->length) {
        char c = parser->text[parser->offset];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        ++parser->offset;
    }
}

static uint32_t value_hex4(value_parser_t *parser)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (parser->offset == parser->length) {
            luaL_error(parser->L, "json.decode: incomplete Unicode escape");
        }
        unsigned char c = parser->text[parser->offset++];
        unsigned digit;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        } else {
            return (luaL_error(parser->L, "json.decode: invalid Unicode escape"), 0);
        }
        value = (value << 4) | digit;
    }
    return value;
}

static void value_unicode(value_parser_t *parser, luaL_Buffer *buffer)
{
    uint32_t code = value_hex4(parser);
    if (code >= 0xd800 && code <= 0xdbff) {
        if (parser->length - parser->offset < 2 || parser->text[parser->offset] != '\\' || parser->text[parser->offset + 1] != 'u') {
            luaL_error(parser->L, "json.decode: missing low surrogate");
        }
        parser->offset += 2;
        uint32_t low = value_hex4(parser);
        if (low < 0xdc00 || low > 0xdfff) {
            luaL_error(parser->L, "json.decode: invalid low surrogate");
        }
        code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
    } else if (code >= 0xdc00 && code <= 0xdfff) {
        luaL_error(parser->L, "json.decode: unpaired surrogate");
    }
    char bytes[4];
    size_t length;
    if (code < 0x80) {
        bytes[0] = (char)code;
        length = 1;
    } else if (code < 0x800) {
        bytes[0] = (char)(0xc0 | (code >> 6)); bytes[1] = (char)(0x80 | (code & 0x3f)); length = 2;
    } else if (code < 0x10000) {
        bytes[0] = (char)(0xe0 | (code >> 12)); bytes[1] = (char)(0x80 | ((code >> 6) & 0x3f));
        bytes[2] = (char)(0x80 | (code & 0x3f)); length = 3;
    } else {
        bytes[0] = (char)(0xf0 | (code >> 18)); bytes[1] = (char)(0x80 | ((code >> 12) & 0x3f));
        bytes[2] = (char)(0x80 | ((code >> 6) & 0x3f)); bytes[3] = (char)(0x80 | (code & 0x3f)); length = 4;
    }
    luaL_addlstring(buffer, bytes, length);
}

static void value_parse_string(value_parser_t *parser)
{
    lua_State *L = parser->L;
    size_t start = ++parser->offset;
    while (parser->offset < parser->length) {
        unsigned char c = parser->text[parser->offset];
        if (c == '"') {
            lua_pushlstring(L, parser->text + start, parser->offset++ - start);
            return;
        }
        if (c < 0x20) {
            luaL_error(L, "json.decode: unescaped control character");
        }
        if (c == '\\') {
            break;
        }
        ++parser->offset;
    }
    // luaL_Buffer contains a sizeable inline buffer. Keep it off task stacks;
    // Lua owns both this object and any buffer growth, including OOM cleanup.
    luaL_Buffer *buffer = lua_newuserdatauv(L, sizeof(*buffer), 0);
    int owner = lua_gettop(L);
    luaL_buffinit(L, buffer);
    luaL_addlstring(buffer, parser->text + start, parser->offset - start);
    while (parser->offset < parser->length) {
        unsigned char c = parser->text[parser->offset++];
        if (c == '"') {
            luaL_pushresult(buffer);
            lua_remove(L, owner);
            return;
        }
        if (c < 0x20) {
            luaL_error(L, "json.decode: unescaped control character");
        }
        if (c == '\\') {
            if (parser->offset == parser->length) {
                luaL_error(L, "json.decode: incomplete escape");
            }
            c = parser->text[parser->offset++];
            switch (c) {
            case '"': case '\\': case '/': break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': value_unicode(parser, buffer); continue;
            default: luaL_error(L, "json.decode: invalid escape");
            }
        }
        luaL_addchar(buffer, c);
    }
    luaL_error(L, "json.decode: unterminated string");
}

static bool value_digit(value_parser_t *parser)
{
    return parser->offset < parser->length && parser->text[parser->offset] >= '0' && parser->text[parser->offset] <= '9';
}

static void value_parse_number(value_parser_t *parser)
{
    lua_State *L = parser->L;
    size_t start = parser->offset;
    if (parser->text[parser->offset] == '-') {
        ++parser->offset;
    }
    if (!value_digit(parser)) {
        luaL_error(L, "json.decode: invalid number");
    }
    if (parser->text[parser->offset++] != '0') {
        while (value_digit(parser)) {
            ++parser->offset;
        }
    }
    if (parser->offset < parser->length && parser->text[parser->offset] == '.') {
        ++parser->offset;
        if (!value_digit(parser)) {
            luaL_error(L, "json.decode: incomplete fraction");
        }
        while (value_digit(parser)) {
            ++parser->offset;
        }
    }
    if (parser->offset < parser->length && (parser->text[parser->offset] == 'e' || parser->text[parser->offset] == 'E')) {
        ++parser->offset;
        if (parser->offset < parser->length && (parser->text[parser->offset] == '+' || parser->text[parser->offset] == '-')) {
            ++parser->offset;
        }
        if (!value_digit(parser)) {
            luaL_error(L, "json.decode: incomplete exponent");
        }
        while (value_digit(parser)) {
            ++parser->offset;
        }
    }
    const char *token = lua_pushlstring(L, parser->text + start, parser->offset - start);
    char *end = NULL;
    errno = 0;
    double number = strtod(token, &end);
    if (errno == ERANGE || !end || *end || !isfinite(number)) {
        luaL_error(L, "json.decode: number out of range");
    }
    if (trunc(number) == number) {
        bool safe = fabs(number) <= VALUE_MAX_SAFE_INTEGER;
        if (safe && number >= (double)LUA_MININTEGER && number <= (double)LUA_MAXINTEGER) {
            lua_pop(L, 1);
            lua_pushinteger(L, (lua_Integer)number);
            return;
        }
        if (!safe || (double)(lua_Number)number != number) {
            // Keep the literal text: no Lua number holds this integer exactly.
            return;
        }
    }
    lua_pop(L, 1);
    lua_Number value = (lua_Number)number;
    if (!isfinite(value) || (number != 0 && value == 0)) {
        luaL_error(L, "json.decode: number exceeds Lua range");
    }
    lua_pushnumber(L, value);
}

static void value_parse(value_parser_t *parser, unsigned depth)
{
    lua_State *L = parser->L;
    if (depth > VALUE_MAX_DEPTH || !lua_checkstack(L, 6)) {
        luaL_error(L, "json.decode: value too deep");
    }
    value_skip_space(parser);
    if (parser->offset == parser->length) {
        luaL_error(L, "json.decode: missing value");
    }
    char c = parser->text[parser->offset];
    if (c == '"') {
        value_parse_string(parser);
    } else if (c == '-' || value_digit(parser)) {
        value_parse_number(parser);
    } else if (c == '[' || c == '{') {
        bool array = c == '[';
        char close = array ? ']' : '}';
        ++parser->offset;
        lua_newtable(L);
        value_set_tag(L, array ? VALUE_ARRAY_MT : VALUE_OBJECT_MT);
        lua_Integer index = 1;
        value_skip_space(parser);
        if (parser->offset < parser->length && parser->text[parser->offset] == close) {
            ++parser->offset;
            return;
        }
        for (;;) {
            if (!array) {
                value_skip_space(parser);
                if (parser->offset == parser->length || parser->text[parser->offset] != '"') {
                    luaL_error(L, "json.decode: expected object key");
                }
                value_parse_string(parser);
                lua_pushvalue(L, -1);
                lua_rawget(L, -3);
                bool exists = !lua_isnil(L, -1);
                lua_pop(L, 1);
                if (exists) {
                    luaL_error(L, "json.decode: duplicate object key");
                }
                value_skip_space(parser);
                if (parser->offset == parser->length || parser->text[parser->offset++] != ':') {
                    luaL_error(L, "json.decode: expected colon");
                }
            }
            value_parse(parser, depth + 1);
            if (array) {
                lua_rawseti(L, -2, index++);
            } else {
                lua_rawset(L, -3);
            }
            value_skip_space(parser);
            if (parser->offset == parser->length) {
                luaL_error(L, "json.decode: unterminated container");
            }
            char delimiter = parser->text[parser->offset++];
            if (delimiter == close) {
                break;
            }
            if (delimiter != ',') {
                luaL_error(L, "json.decode: expected comma");
            }
        }
    } else {
        const char *literal = c == 'n' ? "null" : c == 't' ? "true" : c == 'f' ? "false" : "";
        size_t length = strlen(literal);
        if (!length || parser->length - parser->offset < length || memcmp(parser->text + parser->offset, literal, length)) {
            luaL_error(L, "json.decode: invalid value");
        }
        parser->offset += length;
        if (c == 'n') {
            lua_pushlightuserdata(L, (void *)&s_null);
        } else {
            lua_pushboolean(L, c == 't');
        }
    }
}

void claw_lua_json_decode(lua_State *L, const char *text, size_t length)
{
    if (!text || memchr(text, '\0', length) || !value_utf8_valid(text, length)) {
        luaL_error(L, "json.decode: invalid text");
    }
    if (length > VALUE_MAX_ENCODE_BYTES) {
        luaL_error(L, "json.decode: input exceeds budget");
    }
    value_parser_t parser = {.L = L, .text = text, .length = length};
    value_parse(&parser, 0);
    value_skip_space(&parser);
    if (parser.offset != length) {
        luaL_error(L, "json.decode: trailing data");
    }
}

static int value_decode(lua_State *L)
{
    size_t length;
    const char *text = luaL_checklstring(L, 1, &length);
    claw_lua_json_decode(L, text, length);
    return 1;
}

static int value_decode_pointer(lua_State *L)
{
    const char *text = lua_touserdata(L, 1);
    claw_lua_json_decode(L, text, strlen(text));
    return 1;
}

void claw_lua_json_push_owned(lua_State *L, char *text)
{
    if (!text) {
        luaL_error(L, "missing owned JSON result");
    }
    if (!lua_checkstack(L, 3)) {
        free(text);
        luaL_error(L, "cannot allocate JSON result stack");
    }
    lua_pushcfunction(L, value_decode_pointer);
    lua_pushlightuserdata(L, text);
    int status = lua_pcall(L, 1, 1, 0);
    free(text);
    if (status != LUA_OK) {
        lua_error(L);
    }
}

void claw_lua_json_new_array(lua_State *L)
{
    lua_newtable(L);
    value_set_tag(L, VALUE_ARRAY_MT);
}

static int value_array(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    value_set_tag(L, VALUE_ARRAY_MT);
    return 1;
}

static int value_object(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    value_set_tag(L, VALUE_OBJECT_MT);
    return 1;
}

int claw_lua_json_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"encode", claw_lua_json_encode}, {"decode", value_decode},
        {"array", value_array}, {"object", value_object}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    lua_pushlightuserdata(L, (void *)&s_null);
    lua_setfield(L, -2, "null");
    return 1;
}
