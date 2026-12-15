/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_encoder.h"
#include <stdio.h>
#include <strings.h>

#define AUDIO_ENCODER_META "audio.encoder"
#define AUDIO_WAV_HEADER_BYTES 44
#define AUDIO_WAV_MAX_DATA_BYTES (UINT32_MAX - AUDIO_WAV_HEADER_BYTES)

struct audio_file_encoder {
    audio_encoding_handle_t encoding;
    FILE *file;
    char *path;
    uint64_t bytes;
    uint64_t data_bytes;
    esp_err_t error;
    bool finished;
};

typedef struct {
    claw_lua_guard_t guard;
    audio_file_encoder_handle_t encoder;
} lua_encoder_t;

static void wav_u16(uint8_t *out, uint16_t value)
{
    out[0] = value;
    out[1] = value >> 8;
}
static void wav_u32(uint8_t *out, uint32_t value)
{
    for (size_t i = 0; i < sizeof(value); ++i) {
        out[i] = value >> (8 * i);
    }
}

static void wav_header(uint8_t *header, uint32_t bytes, const audio_format_t *format)
{
    memcpy(header, "RIFF", 4); wav_u32(header + 4, bytes + 36);
    memcpy(header + 8, "WAVEfmt ", 8); wav_u32(header + 16, 16);
    wav_u16(header + 20, 1); wav_u16(header + 22, format->channels);
    wav_u32(header + 24, format->sample_rate); wav_u32(header + 28, format->sample_rate * format->bytes_per_frame);
    wav_u16(header + 32, format->bytes_per_frame); wav_u16(header + 34, format->bits);
    memcpy(header + 36, "data", 4); wav_u32(header + 40, bytes);
}

static esp_err_t file_write(audio_file_encoder_handle_t e, const uint8_t *data, size_t bytes, bool payload)
{
    size_t offset = 0;
    while (offset < bytes) {
        size_t count = fwrite(data + offset, 1, bytes - offset, e->file);
        offset += count; e->bytes += count;
        if (payload) {
            e->data_bytes += count;
        }
        if (!count || ferror(e->file)) {
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

static esp_err_t file_emit(const uint8_t *data, size_t bytes, void *ctx)
{
    audio_file_encoder_handle_t e = ctx;
    if (audio_encoding_config(e->encoding)->kind == AUDIO_ENCODING_WAV && bytes > AUDIO_WAV_MAX_DATA_BYTES - e->data_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    return file_write(e, data, bytes, true);
}

void audio_file_encoder_delete(audio_file_encoder_handle_t e)
{
    if (!e) {
        return;
    }
    if (e->file) {
        fclose(e->file);
        e->file = NULL;
    }
    audio_encoding_delete(e->encoding); e->encoding = NULL;
    free(e->path); e->path = NULL;
    free(e); e = NULL;
}

esp_err_t audio_file_encoder_create(const char *path, const audio_encoding_config_t *config, audio_file_encoder_handle_t *out)
{
    if (!path || !*path || !config || !out || (config->kind != AUDIO_ENCODING_WAV && config->kind != AUDIO_ENCODING_AAC)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    audio_file_encoder_handle_t e = calloc(1, sizeof(*e));
    if (!e) {
        return ESP_ERR_NO_MEM;
    }
    e->path = strdup(path);
    esp_err_t err = e->path ? audio_encoding_create(config, &e->encoding) : ESP_ERR_NO_MEM;
    /* Validate and allocate the codec before creating or truncating a file. */
    if (err == ESP_OK) {
        e->file = fopen(path, "wb");
        if (!e->file) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && config->kind == AUDIO_ENCODING_WAV) {
        uint8_t header[AUDIO_WAV_HEADER_BYTES];
        wav_header(header, 0, &config->output);
        err = file_write(e, header, sizeof(header), false);
    }
    if (err != ESP_OK) {
        audio_file_encoder_delete(e);
        return err;
    }
    *out = e;
    return ESP_OK;
}

esp_err_t audio_file_encoder_write(audio_file_encoder_handle_t e, const void *pcm, size_t bytes)
{
    if (!e || (!pcm && bytes) || bytes > AUDIO_ENCODER_MAX_INPUT_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!e->file || e->finished || e->error) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t frame = audio_encoding_config(e->encoding)->input.bytes_per_frame;
    if (bytes % frame) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t block = audio_encoding_block_bytes(e->encoding);
    esp_err_t err = ESP_OK;
    for (size_t offset = 0; offset < bytes && err == ESP_OK;) {
        size_t count = bytes - offset < block ? bytes - offset : block;
        err = audio_encoding_write(e->encoding, (const uint8_t *)pcm + offset, count, file_emit, e);
        offset += count;
    }
    if (err != ESP_OK) {
        e->error = err;
    }
    return err;
}

esp_err_t audio_file_encoder_finish(audio_file_encoder_handle_t e)
{
    if (!e) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->finished) {
        return ESP_OK;
    }
    if (!e->file || e->error) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = audio_encoding_finish(e->encoding, file_emit, e);
    if (err == ESP_OK && audio_encoding_config(e->encoding)->kind == AUDIO_ENCODING_WAV) {
        uint8_t header[AUDIO_WAV_HEADER_BYTES];
        wav_header(header, e->data_bytes, &audio_encoding_config(e->encoding)->output);
        if (fseek(e->file, 0, SEEK_SET) != 0 || fwrite(header, 1, sizeof(header), e->file) != sizeof(header)) {
            err = ESP_FAIL;
        }
    }
    if (fflush(e->file) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (fclose(e->file) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    e->file = NULL; e->error = err;
    e->finished = err == ESP_OK;
    return err;
}

int audio_file_encoder_info(lua_State *L, audio_file_encoder_handle_t e)
{
    audio_encoding_info(L, e->encoding);
    lua_pushstring(L, e->path); lua_setfield(L, -2, "path");
    audio_set_count(L, "bytes", e->bytes);
    if (e->error) {
        lua_pushliteral(L, "failed"); lua_setfield(L, -2, "state");
        lua_pushstring(L, esp_err_to_name(e->error)); lua_setfield(L, -2, "last_error");
    }
    return 1;
}

audio_encoding_kind_t audio_file_encoder_kind(lua_State *L, int index, const char *path)
{
    const char *suffix = strrchr(path, '.');
    const char *inferred = suffix && !strcasecmp(suffix, ".wav") ? "wav" : suffix && !strcasecmp(suffix, ".aac") ? "aac" : NULL;
    if (lua_isnoneornil(L, index)) {
        luaL_argcheck(L, inferred != NULL, index, "format is required for this file suffix");
        return !strcmp(inferred, "wav") ? AUDIO_ENCODING_WAV : AUDIO_ENCODING_AAC;
    }
    lua_getfield(L, index, "format");
    static const char *const formats[] = {"wav", "aac", NULL};
    int kind = luaL_checkoption(L, -1, inferred, formats); lua_pop(L, 1);
    return kind ? AUDIO_ENCODING_AAC : AUDIO_ENCODING_WAV;
}

static lua_encoder_t *check_encoder(lua_State *L)
{
    lua_encoder_t *e = luaL_checkudata(L, 1, AUDIO_ENCODER_META);
    luaL_argcheck(L, e->encoder != NULL, 1, "encoder is closed");
    return e;
}

static void encoder_release(claw_lua_guard_t *guard)
{
    lua_encoder_t *e = (lua_encoder_t *)guard;
    audio_file_encoder_delete(e->encoder); e->encoder = NULL;
    claw_lua_guard_detach(guard);
}

static int encoder_close(lua_State *L)
{
    encoder_release(&((lua_encoder_t *)luaL_checkudata(L, 1, AUDIO_ENCODER_META))->guard);
    return audio_ok(L, ESP_OK, "io_error");
}

int lua_audio_encoder_new(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "path"); const char *path = audio_check_file_path(L, -1, true);
    lua_getfield(L, 1, "sample_rate"); luaL_checkinteger(L, -1); lua_pop(L, 1);
    audio_format_t format = audio_parse_format(L, 1, false, false);
    audio_encoding_config_t config = audio_encoding_options(L, 1, audio_file_encoder_kind(L, 1, path), &format);
    lua_encoder_t *e = lua_newuserdata(L, sizeof(*e)); memset(e, 0, sizeof(*e));
    luaL_setmetatable(L, AUDIO_ENCODER_META);
    claw_lua_guard_attach(L, &e->guard, "audio.encoder", encoder_release);
    esp_err_t err = audio_file_encoder_create(path, &config, &e->encoder);
    if (err == ESP_ERR_INVALID_ARG) {
        return luaL_argerror(L, 1, "unsupported file encoder configuration");
    }
    return err == ESP_OK ? 1 : audio_error(L, err, "io_error");
}

static int encoder_write(lua_State *L)
{
    audio_file_encoder_handle_t e = check_encoder(L)->encoder;
    size_t bytes;
    const uint8_t *pcm = audio_bytes(L, 2, 3, audio_encoding_config(e->encoding)->input.bytes_per_frame, &bytes);
    luaL_argcheck(L, bytes <= AUDIO_ENCODER_MAX_INPUT_BYTES, 2, "encoding block is too large");
    size_t block = audio_encoding_block_bytes(e->encoding);
    esp_err_t err = ESP_OK;
    if (!bytes) {
        err = audio_file_encoder_write(e, pcm, 0);
    }
    for (size_t offset = 0; offset < bytes && err == ESP_OK;) {
        size_t count = bytes - offset < block ? bytes - offset : block;
        err = audio_file_encoder_write(e, pcm + offset, count);
        offset += count;
        claw_lua_runtime_check_interrupt(L);
    }
    if (err != ESP_OK) {
        return audio_error(L, err, "io_error");
    }
    lua_pushinteger(L, bytes);
    return 1;
}

static int encoder_finish(lua_State *L)
{
    audio_file_encoder_handle_t e = check_encoder(L)->encoder;
    esp_err_t err = audio_file_encoder_finish(e);
    claw_lua_runtime_check_interrupt(L);
    return err == ESP_OK ? audio_file_encoder_info(L, e) : audio_error(L, err, "io_error");
}

static int encoder_info(lua_State *L)
{
    return audio_file_encoder_info(L, check_encoder(L)->encoder);
}

void audio_register_encoder(lua_State *L)
{
    static const luaL_Reg methods[] = {{"write", encoder_write}, {"finish", encoder_finish}, {"info", encoder_info}, {"close", encoder_close}, {NULL, NULL}};
    audio_create_meta(L, AUDIO_ENCODER_META, methods, encoder_close, NULL);
}
