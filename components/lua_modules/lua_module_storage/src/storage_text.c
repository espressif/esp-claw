/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <errno.h>
#include <string.h>
#include <strings.h>
#include "lauxlib.h"
#include "esp_timer.h"
#include "claw_lua_value.h"

struct storage_scope_t {
    FILE *files[3];
    DIR *directories[STORAGE_TEXT_DEPTH_MAX + 1];
};
static int scope_close(lua_State *L)
{
    storage_scope_handle_t scope = lua_touserdata(L, 1);
    for (unsigned i = 0; i < 3; ++i) {
        storage_scope_close(scope, i);
    }
    for (unsigned i = 0; i <= STORAGE_TEXT_DEPTH_MAX; ++i) {
        storage_scope_closedir(scope, i);
    }
    return 0;
}

storage_scope_handle_t storage_scope_new(lua_State *L)
{
    if (luaL_newmetatable(L, "storage.text_resources")) {
        lua_pushcfunction(L, scope_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, scope_close);
        lua_setfield(L, -2, "__close");
    }
    storage_scope_handle_t scope = lua_newuserdata(L, sizeof(*scope));
    memset(scope, 0, sizeof(*scope));
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);
    lua_toclose(L, -1);
    return scope;
}

FILE *storage_scope_open(storage_scope_handle_t s, unsigned i, const char *p, const char *m)
{
    storage_scope_close(s, i);
    return s->files[i] = fopen(p, m);
}

void storage_scope_close(storage_scope_handle_t s, unsigned i)
{
    if (s->files[i]) {
        fclose(s->files[i]);
        s->files[i] = NULL;
    }
}

bool storage_scope_finish(storage_scope_handle_t s, unsigned i)
{
    FILE *f = s->files[i];
    s->files[i] = NULL;
    return !f || fclose(f) == 0;
}

DIR *storage_scope_opendir(storage_scope_handle_t s, unsigned i, const char *p)
{
    storage_scope_closedir(s, i);
    return s->directories[i] = opendir(p);
}

void storage_scope_closedir(storage_scope_handle_t s, unsigned i)
{
    if (s->directories[i]) {
        closedir(s->directories[i]);
        s->directories[i] = NULL;
    }
}

void *storage_work_new(lua_State *L, size_t bytes)
{
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    lua_toclose(L, -1);
    if (claw_lua_buffer_resize(buffer, bytes) != ESP_OK) {
        luaL_error(L, "storage work allocation failed");
    }
    return claw_lua_buffer_data(buffer);
}

bool storage_text_internal(const char *p)
{
    static const char *suffixes[] = { ".claw-edit.new", ".claw-edit.bak", ".claw-edit.txn" };
    for (const char *part = p; *part;) {
        if (*part == '/') {
            ++part;
        }
        size_t n = strcspn(part, "/");
        for (unsigned i = 0; i < 3; ++i) {
            size_t bytes = strlen(suffixes[i]);
            if (n >= bytes && !strncasecmp(part + n - bytes, suffixes[i], bytes)) {
                return true;
            }
        }
        part += n;
    }
    return false;
}

int storage_text_stat(const char *p, struct stat *s)
{
#ifdef ESP_PLATFORM
    return stat(p, s);
#else
    return lstat(p, s);
#endif
}

const char *storage_text_string(lua_State *L, int i, size_t *n)
{
    const char *s = luaL_checklstring(L, i, n);
    luaL_argcheck(L, strlen(s) == *n, i, "string contains a NUL byte");
    return s;
}

const char *storage_text_path(lua_State *L, int i, bool write, bool recursive)
{
    size_t n;
    const char *p = storage_text_string(L, i, &n);
    luaL_argcheck(L, n < STORAGE_TEXT_PATH_MAX - 20, i, "path is too long");
    luaL_argcheck(L, !storage_text_internal(p), i, "reserved edit recovery path");
    luaL_argcheck(L, claw_lua_runtime_path_access(L, p, write, recursive), i,
                  "path is outside the permitted storage scope");
#ifndef ESP_PLATFORM
    char *check = storage_work_new(L, n + 1);
    memcpy(check, p, n + 1);
    struct stat *s = storage_work_new(L, sizeof(*s));
    for (size_t j = 1; j <= n; ++j) {
        if (check[j] == '/' || !check[j]) {
            char c = check[j];
            check[j] = 0;
            luaL_argcheck(
                L, lstat(check, s) != 0 || !S_ISLNK(s->st_mode), i, "symlink paths are unsupported");
            check[j] = c;
        }
    }
#endif
    return p;
}

int storage_text_error(lua_State *L, const char *code, const char *message)
{
    lua_pushnil(L);
    lua_createtable(L, 0, 2);
    lua_pushstring(L, code);
    lua_setfield(L, -2, "code");
    lua_pushstring(L, message);
    lua_setfield(L, -2, "message");
    return 2;
}

size_t storage_text_option(lua_State *L, int o, const char *name, size_t fallback, size_t min, size_t max)
{
    if (lua_isnoneornil(L, o)) {
        return fallback;
    }
    luaL_checktype(L, o, LUA_TTABLE);
    lua_getfield(L, o, name);
    lua_Integer v = lua_isnil(L, -1) ? (lua_Integer)fallback : luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, v >= 0 && (uint64_t)v >= min && (uint64_t)v <= max, o, "option outside supported range");
    return (size_t)v;
}

bool storage_text_boolean(lua_State *L, int o, const char *name, bool fallback)
{
    if (lua_isnoneornil(L, o)) {
        return fallback;
    }
    luaL_checktype(L, o, LUA_TTABLE);
    lua_getfield(L, o, name);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
    }
    bool value = lua_isnil(L, -1) ? fallback : lua_toboolean(L, -1);
    lua_pop(L, 1);
    return value;
}

typedef struct {
    size_t bytes, limit;
} text_count_t;
static bool text_count(void *p, const char *data, size_t bytes)
{
    (void)data;
    text_count_t *c = p;
    if (bytes > c->limit - c->bytes) {
        return false;
    }
    c->bytes += bytes;
    return true;
}

bool storage_text_fits(lua_State *L, int i, size_t max, size_t reserve)
{
    if (reserve > max) {
        return false;
    }
    text_count_t c = { .limit = max - reserve };
    return claw_lua_json_write(L, i, text_count, &c) == CLAW_LUA_VALUE_OK;
}

/* Strict scalar UTF-8 validation, including overlong encodings and surrogates. */
typedef struct {
    uint32_t value, min;
    unsigned remaining;
    bool valid;
} utf8_t;
static void utf8_byte(utf8_t *s, unsigned char c)
{
    if (!s->valid) {
        return;
    }
    if (s->remaining) {
        if ((c & 0xc0) != 0x80) {
            s->valid = false;
            return;
        }
        s->value = (s->value << 6) | (c & 63);
        if (!--s->remaining
                && (s->value < s->min || s->value > 0x10ffff || (s->value >= 0xd800 && s->value <= 0xdfff))) {
            s->valid = false;
        }
    } else if (!c) {
        s->valid = false;
    } else if (c < 0x80) {
        return;
    } else if (c >= 0xc2 && c <= 0xdf) {
        s->remaining = 1;
        s->value = c & 31;
        s->min = 0x80;
    } else if (c >= 0xe0 && c <= 0xef) {
        s->remaining = 2;
        s->value = c & 15;
        s->min = 0x800;
    } else if (c >= 0xf0 && c <= 0xf4) {
        s->remaining = 3;
        s->value = c & 7;
        s->min = 0x10000;
    } else {
        s->valid = false;
    }
}

bool storage_text_utf8(const char *p, size_t n)
{
    utf8_t s = { .valid = true };
    for (size_t i = 0; i < n; ++i) {
        utf8_byte(&s, (unsigned char)p[i]);
    }
    return s.valid && !s.remaining;
}

static void position_byte(storage_position_t *p, unsigned char c)
{
    ++p->offset;
    if (c == '\n') {
        ++p->line;
        p->column = 1;
        if (p->previous_count == STORAGE_TEXT_CONTEXT_MAX + 1) {
            memmove(p->previous, p->previous + 1, STORAGE_TEXT_CONTEXT_MAX * sizeof(size_t));
            --p->previous_count;
        }
        p->previous[p->previous_count++] = p->offset;
    } else if ((c & 0xc0) != 0x80) {
        ++p->column;
    }
}

const char *storage_fingerprint(lua_State *L, FILE *f, storage_sha_handle_t h, void *work, char out[65],
                                size_t offset, storage_position_t *pos, bool *text, size_t *scanned, int64_t deadline)
{
    if (fseek(f, 0, SEEK_SET) || !storage_sha_reset(h)) {
        return "io_error";
    }
    utf8_t utf = { .valid = true };
    size_t total = 0;
    bool invalid_cursor = false;
    if (pos) {
        *pos = (storage_position_t) {
            .line = 1, .column = 1, .previous_count = 1
        };
    }
    for (;;) {
        if (claw_lua_runtime_stop_requested(L)) {
            return "cancelled";
        }
        if (deadline && esp_timer_get_time() >= deadline) {
            return "time_limit";
        }
        size_t n = fread(work, 1, STORAGE_TEXT_IO_BYTES, f);
        if (n > STORAGE_TEXT_FILE_MAX - total) {
            return "file_too_large";
        }
        if (!storage_sha_update(h, work, n)) {
            return "hash_failed";
        }
        for (size_t i = 0; i < n; ++i) {
            unsigned char c = ((unsigned char *)work)[i];
            if (pos && total + i == offset && utf.remaining) {
                invalid_cursor = true;
            }
            utf8_byte(&utf, c);
            if (pos && total + i < offset) {
                position_byte(pos, c);
            }
        }
        total += n;
        if (scanned) {
            *scanned += n;
        }
        if (n < STORAGE_TEXT_IO_BYTES) {
            if (ferror(f)) {
                return "io_error";
            }
            break;
        }
    }

    *text = utf.valid && !utf.remaining;
    if (!storage_sha_finish(h, out)) {
        return "hash_failed";
    }
    if (invalid_cursor || offset > total) {
        return "invalid_cursor";
    }
    return NULL;
}

struct storage_reader_t {
    FILE *file;
    unsigned char *buffer;
    size_t used, next, bytes;
    storage_position_t position;
};
storage_reader_handle_t storage_reader_new(lua_State *L, FILE *file, void *buffer)
{
    storage_reader_handle_t r = lua_newuserdata(L, sizeof(*r));
    *r = (struct storage_reader_t) {
        .file = file, .buffer = buffer, .position = { .line = 1, .column = 1, .previous_count = 1 }
    };
    return r;
}

void storage_reader_file(storage_reader_handle_t r, FILE *f)
{
    r->file = f;
    r->bytes = 0;
}

bool storage_reader_seek(storage_reader_handle_t r, const storage_position_t *p)
{
    if (fseek(r->file, (long)p->offset, SEEK_SET)) {
        return false;
    }
    r->used = r->next = 0;
    r->position = *p;
    return true;
}

void storage_reader_position(storage_reader_handle_t r, storage_position_t *p)
{
    *p = r->position;
}

size_t storage_reader_bytes(storage_reader_handle_t r)
{
    return r->bytes;
}

static int reader_peek(storage_reader_handle_t r)
{
    if (r->next == r->used) {
        r->used = fread(r->buffer, 1, STORAGE_TEXT_IO_BYTES, r->file);
        r->next = 0;
        r->bytes += r->used;
    }
    return r->next < r->used ? r->buffer[r->next] : EOF;
}

static int reader_take(storage_reader_handle_t r)
{
    int c = reader_peek(r);
    if (c != EOF) {
        ++r->next;
        position_byte(&r->position, (unsigned char)c);
    }
    return c;
}

int storage_reader_fragment(
    storage_reader_handle_t r, char *out, size_t max, size_t *length, bool *continued, bool *eof)
{
    size_t n = 0;
    bool any = false;
    *continued = false;
    while (reader_peek(r) != EOF) {
        int c = reader_peek(r);
        size_t width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if (c != '\n' && n + width > max) {
            *continued = true;
            break;
        }
        any = true;
        c = reader_take(r);
        if (c == '\n') {
            break;
        }
        if (c == '\r' && reader_peek(r) == '\n') {
            reader_take(r);
            break;
        }
        out[n++] = (char)c;
        for (size_t j = 1; j < width; ++j) {
            c = reader_take(r);
            if (c == EOF) {
                return -1;
            }
            out[n++] = (char)c;
        }
    }
    *length = n;
    *eof = reader_peek(r) == EOF;
    if (ferror(r->file) || !storage_text_utf8(out, n)) {
        return -1;
    }
    return any ? 1 : 0;
}

void storage_text_cursor(lua_State *L, const char *p, const char *v, const storage_position_t *pos)
{
    lua_createtable(L, 0, 5);
    lua_pushstring(L, p);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, v);
    lua_setfield(L, -2, "version");
    lua_pushinteger(L, (lua_Integer)pos->offset);
    lua_setfield(L, -2, "offset");
    lua_pushinteger(L, (lua_Integer)pos->line);
    lua_setfield(L, -2, "line");
    lua_pushinteger(L, (lua_Integer)pos->column);
    lua_setfield(L, -2, "column");
}

bool storage_text_resume(lua_State *L, int o, const char *p, const char **version, size_t *offset)
{
    if (lua_isnoneornil(L, o)) {
        return false;
    }
    lua_getfield(L, o, "cursor");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    luaL_checktype(L, -1, LUA_TTABLE);
    int c = lua_gettop(L);
    lua_getfield(L, c, "path");
    luaL_argcheck(L, !strcmp(luaL_checkstring(L, -1), p), o, "cursor path mismatch");
    lua_pop(L, 1);
    lua_getfield(L, c, "version");
    size_t n;
    *version = storage_text_string(L, -1, &n);
    luaL_argcheck(L, n == 64, o, "invalid cursor version");
    *offset = storage_text_option(L, c, "offset", 0, 0, STORAGE_TEXT_FILE_MAX);
    /* Keep the cursor/version on the stack so the borrowed string stays rooted. */
    return true;
}
