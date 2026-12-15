/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_encoding.h"

#define AUDIO_STREAM_ENCODER_META "audio.stream_encoder"

typedef struct {
    claw_lua_guard_t guard;
    audio_encoding_handle_t encoding;
} lua_stream_encoder_t;

typedef struct {
    lua_State *L;
    int table;
    lua_Integer count;
} encoding_packets_t;

static esp_err_t stream_emit(const uint8_t *data, size_t bytes, void *ctx)
{
    encoding_packets_t *packets = ctx;
    lua_pushlstring(packets->L, (const char *)data, bytes);
    lua_rawseti(packets->L, packets->table, ++packets->count);
    claw_lua_runtime_check_interrupt(packets->L);
    return ESP_OK;
}

static lua_stream_encoder_t *check_stream_encoder(lua_State *L)
{
    lua_stream_encoder_t *e = luaL_checkudata(L, 1, AUDIO_STREAM_ENCODER_META);
    luaL_argcheck(L, e->encoding != NULL, 1, "stream encoder is closed");
    return e;
}

static void stream_encoder_release(claw_lua_guard_t *guard)
{
    lua_stream_encoder_t *e = (lua_stream_encoder_t *)guard;
    audio_encoding_delete(e->encoding); e->encoding = NULL;
    claw_lua_guard_detach(guard);
}

static int stream_encoder_close(lua_State *L)
{
    stream_encoder_release(&((lua_stream_encoder_t *)luaL_checkudata(L, 1, AUDIO_STREAM_ENCODER_META))->guard);
    return audio_ok(L, ESP_OK, "encode_error");
}

int lua_audio_stream_encoder_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "path"); bool path_absent = lua_isnil(L, -1); lua_pop(L, 1);
    luaL_argcheck(L, path_absent, 1, "stream_encoder does not accept path");
    lua_getfield(L, 1, "sample_rate"); luaL_checkinteger(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "format");
    static const char *const formats[] = {"aac", "opus", NULL};
    int kind = luaL_checkoption(L, -1, NULL, formats); lua_pop(L, 1);
    audio_format_t format = audio_parse_format(L, 1, false, false);
    audio_encoding_config_t config = audio_encoding_options(L, 1, kind ? AUDIO_ENCODING_OPUS : AUDIO_ENCODING_AAC, &format);
    lua_stream_encoder_t *e = lua_newuserdata(L, sizeof(*e)); memset(e, 0, sizeof(*e));
    luaL_setmetatable(L, AUDIO_STREAM_ENCODER_META);
    claw_lua_guard_attach(L, &e->guard, "audio.stream_encoder", stream_encoder_release);
    esp_err_t err = audio_encoding_create(&config, &e->encoding);
    if (err == ESP_ERR_INVALID_ARG) {
        return luaL_argerror(L, 1, "unsupported encoder configuration");
    }
    return err == ESP_OK ? 1 : audio_error(L, err, "encode_error");
}

static int stream_encoder_encode(lua_State *L)
{
    audio_encoding_handle_t e = check_stream_encoder(L)->encoding;
    size_t bytes;
    const uint8_t *pcm = audio_bytes(L, 2, 3, audio_encoding_config(e)->input.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes <= AUDIO_ENCODER_MAX_INPUT_BYTES, 2, "encoding block is too large");
    if (audio_encoding_stats(e).state != AUDIO_ENCODING_OPEN) {
        return audio_error(L, ESP_ERR_INVALID_STATE, "encode_error");
    }
    lua_newtable(L);
    encoding_packets_t packets = {.L = L, .table = lua_gettop(L)};
    size_t block = audio_encoding_block_bytes(e);
    for (size_t offset = 0; offset < bytes;) {
        size_t count = bytes - offset < block ? bytes - offset : block;
        esp_err_t err = audio_encoding_write(e, pcm + offset, count, stream_emit, &packets);
        if (err != ESP_OK) {
            return audio_error(L, err, "encode_error");
        }
        offset += count;
        claw_lua_runtime_check_interrupt(L);
    }
    return 1;
}

static int stream_encoder_finish(lua_State *L)
{
    audio_encoding_handle_t e = check_stream_encoder(L)->encoding;
    lua_newtable(L);
    encoding_packets_t packets = {.L = L, .table = lua_gettop(L)};
    esp_err_t err = audio_encoding_finish(e, stream_emit, &packets);
    claw_lua_runtime_check_interrupt(L);
    return err == ESP_OK ? 1 : audio_error(L, err, "encode_error");
}

static int stream_encoder_info(lua_State *L)
{
    return audio_encoding_info(L, check_stream_encoder(L)->encoding);
}

static int stream_encoder_reset(lua_State *L)
{
    esp_err_t err = audio_encoding_reset(check_stream_encoder(L)->encoding);
    claw_lua_runtime_check_interrupt(L);
    return audio_ok(L, err, "encode_error");
}

void audio_register_stream_encoder(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"encode", stream_encoder_encode}, {"finish", stream_encoder_finish}, {"reset", stream_encoder_reset}, {"info", stream_encoder_info}, {"close", stream_encoder_close}, {NULL, NULL},
    };
    audio_create_meta(L, AUDIO_STREAM_ENCODER_META, methods, stream_encoder_close, NULL);
}
