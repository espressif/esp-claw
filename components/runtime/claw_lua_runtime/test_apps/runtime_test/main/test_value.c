/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_lua_value.h"
#include "lauxlib.h"
#include "lualib.h"
#include "unity.h"

#define ORACLE_SEED          427U
#define ORACLE_CASES         200
#define ORACLE_SCALAR_DEPTH  4
#define ORACLE_MAX_ITEMS     8
#define ORACLE_MAX_CHARS     30
#define ORACLE_KEY_BYTES     16
#define FAULT_BUDGETS        160
#define UTF8_ESCAPE_BYTES    6

extern const char json_roundtrip_lua_start[] asm("_binary_json_roundtrip_lua_start");
extern const char json_roundtrip_lua_end[] asm("_binary_json_roundtrip_lua_end");

typedef struct {
    size_t remaining;
    bool enabled;
} fault_allocator_t;

static void *fault_alloc(void *ctx, void *ptr, size_t old_size, size_t size)
{
    fault_allocator_t *fault = ctx;
    if (!size) {
        free(ptr);
        return NULL;
    }
    if ((!ptr || size > old_size) && fault->enabled) {
        if (!fault->remaining) {
            return NULL;
        }
        --fault->remaining;
    }
    return realloc(ptr, size);
}

static int load_json(lua_State *L)
{
    luaL_requiref(L, "json", claw_lua_json_open, 1);
    return 0;
}

static bool refuse_write(void *ctx, const char *data, size_t length)
{
    (void)ctx;
    (void)data;
    (void)length;
    return false;
}

static lua_State *new_json_state(void)
{
    lua_State *L = luaL_newstate();
    TEST_ASSERT_NOT_NULL(L);
    luaL_openlibs(L);
    load_json(L);
    lua_pop(L, 1);
    return L;
}

TEST_CASE("value pushes uint64 losslessly and refuses failed writers", "[value]")
{
    lua_State *L = new_json_state();
    claw_lua_value_push_uint64(L, 16777217);
    TEST_ASSERT_TRUE(lua_isinteger(L, -1) && lua_tointeger(L, -1) == 16777217);
    claw_lua_value_push_uint64(L, UINT64_MAX);
    TEST_ASSERT_EQUAL_STRING("18446744073709551615", lua_tostring(L, -1));
    lua_pop(L, 2);
    lua_pushliteral(L, "result");
    TEST_ASSERT_EQUAL(CLAW_LUA_VALUE_WRITE, claw_lua_json_write(L, -1, refuse_write, NULL));
    lua_close(L);
}

TEST_CASE("value passes the json module round-trip contract script", "[value]")
{
    lua_State *L = new_json_state();
    size_t length = (size_t)(json_roundtrip_lua_end - json_roundtrip_lua_start);
    if (length && !json_roundtrip_lua_start[length - 1]) {
        --length;
    }
    int status = luaL_loadbuffer(L, json_roundtrip_lua_start, length, "@json_roundtrip.lua");
    if (status == LUA_OK) {
        status = lua_pcall(L, 0, 0, 0);
    }
    TEST_ASSERT_EQUAL_MESSAGE(LUA_OK, status, lua_tostring(L, -1));
    lua_close(L);
}

static uint32_t next_random(uint32_t *state)
{
    // xorshift32: a fixed seed keeps every run on the same generated corpus.
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static cJSON *random_value(uint32_t *rng, int depth)
{
    // NUL is omitted because cJSON strings are C strings; json_roundtrip.lua covers it.
    static const char *const glyphs[] = {"a", "b", "c", "\xe6\x90\x9c", "\xe7\xb4\xa2", "\xf0\x9f\x98\x80", "\\", "\"", "\n"};
    uint32_t choice = next_random(rng) % (depth >= ORACLE_SCALAR_DEPTH ? 4 : 6);
    if (choice == 0) {
        return cJSON_CreateNull();
    }
    if (choice == 1) {
        return cJSON_CreateBool(next_random(rng) & 1);
    }
    if (choice == 2) {
        return cJSON_CreateNumber((double)(int32_t)next_random(rng));
    }
    if (choice == 3) {
        char text[ORACLE_MAX_CHARS * 4 + 1] = "";
        for (uint32_t i = 0, n = next_random(rng) % ORACLE_MAX_CHARS; i < n; ++i) {
            strlcat(text, glyphs[next_random(rng) % (sizeof(glyphs) / sizeof(glyphs[0]))], sizeof(text));
        }
        return cJSON_CreateString(text);
    }
    uint32_t count = next_random(rng) % ORACLE_MAX_ITEMS;
    cJSON *container = choice == 4 ? cJSON_CreateArray() : cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(container);
    for (uint32_t i = 0; i < count; ++i) {
        cJSON *item = random_value(rng, depth + 1);
        TEST_ASSERT_NOT_NULL(item);
        if (choice == 4) {
            TEST_ASSERT_TRUE(cJSON_AddItemToArray(container, item));
        } else {
            char key[ORACLE_KEY_BYTES];
            snprintf(key, sizeof(key), "key%u", (unsigned)i);
            TEST_ASSERT_TRUE(cJSON_AddItemToObject(container, key, item));
        }
    }
    return container;
}

static size_t append_escape(char *out, uint32_t unit)
{
    snprintf(out, UTF8_ESCAPE_BYTES + 1, "\\u%04x", (unsigned)unit);
    return UTF8_ESCAPE_BYTES;
}

// Rewrites every non-ASCII code point as \u escapes (surrogate pairs above the BMP) to exercise the decoder.
static char *ascii_escape(const char *json)
{
    size_t length = strlen(json);
    char *out = malloc(length * UTF8_ESCAPE_BYTES * 2 + 1);
    TEST_ASSERT_NOT_NULL(out);
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)json; *p;) {
        if (*p < 0x80) {
            out[used++] = (char) * p++;
            continue;
        }
        int extra = *p >= 0xf0 ? 3 : *p >= 0xe0 ? 2 : 1;
        uint32_t cp = *p++ & (0x3f >> extra);
        for (int i = 0; i < extra; ++i) {
            cp = (cp << 6) | (*p++ & 0x3f);
        }
        if (cp > 0xffff) {
            cp -= 0x10000;
            used += append_escape(out + used, 0xd800 | (cp >> 10));
            used += append_escape(out + used, 0xdc00 | (cp & 0x3ff));
        } else {
            used += append_escape(out + used, cp);
        }
    }
    out[used] = '\0';
    return out;
}

TEST_CASE("value json round trips match an independent cJSON oracle", "[value]")
{
    lua_State *L = new_json_state();
    TEST_ASSERT_EQUAL(LUA_OK, luaL_loadstring(L, "local j=require('json'); return function(s) return j.encode(j.decode(s)) end"));
    TEST_ASSERT_EQUAL(LUA_OK, lua_pcall(L, 0, 1, 0));
    uint32_t rng = ORACLE_SEED;
    for (int i = 0; i < ORACLE_CASES; ++i) {
        cJSON *expected = cJSON_CreateObject();
        TEST_ASSERT_NOT_NULL(expected);
        TEST_ASSERT_NOT_NULL(cJSON_AddNumberToObject(expected, "case", i));
        TEST_ASSERT_TRUE(cJSON_AddItemToObject(expected, "value", random_value(&rng, 0)));
        char *printed = cJSON_PrintUnformatted(expected);
        TEST_ASSERT_NOT_NULL(printed);
        char *input = ascii_escape(printed);
        lua_pushvalue(L, -1);
        lua_pushstring(L, input);
        TEST_ASSERT_EQUAL_MESSAGE(LUA_OK, lua_pcall(L, 1, 1, 0), input);
        cJSON *actual = cJSON_Parse(lua_tostring(L, -1));
        TEST_ASSERT_TRUE_MESSAGE(actual && cJSON_Compare(expected, actual, true), input);
        lua_pop(L, 1);
        cJSON_Delete(actual);
        cJSON_free(printed);
        free(input);
        cJSON_Delete(expected);
    }
    lua_close(L);
}

TEST_CASE("value releases Lua and native buffers when allocations fail", "[value]")
{
    // Fail while decoding escaped strings, pushing values and encoding.
    for (size_t budget = 0; budget < FAULT_BUDGETS; ++budget) {
        fault_allocator_t fault = {0};
        lua_State *L = lua_newstate(fault_alloc, &fault, 0);
        TEST_ASSERT_NOT_NULL(L);
        luaL_openlibs(L);
        lua_pushcfunction(L, load_json);
        TEST_ASSERT_EQUAL(LUA_OK, lua_pcall(L, 0, 0, 0));
        TEST_ASSERT_EQUAL(LUA_OK, luaL_loadstring(L,
                                                  "local j=require('json'); local v=j.decode([[{\"a\":[1,null,3],\"b\":{\"k\":\"text\\u0000\\ud83d\\ude00\"}}]]); "
                                                  "return j.encode({v,v,v,v,v})"));
        fault.enabled = true;
        fault.remaining = budget;
        int status = lua_pcall(L, 0, LUA_MULTRET, 0);
        TEST_ASSERT_TRUE(status == LUA_OK || status == LUA_ERRMEM || status == LUA_ERRRUN);
        fault.enabled = false;
        lua_close(L);
    }
}
