/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <string.h>
#include "lauxlib.h"
#include "claw_lua_value.h"

int storage_read_lines(lua_State *L)
{
    lua_settop(L, 2);
    luaL_checkstack(L, 40, "storage call resources");
    const char *path = storage_text_path(L, 1, false, false);
    const char *recovery_error = storage_edit_recover(L, path);
    if (recovery_error) {
        return storage_text_error(L, recovery_error, "cannot recover edit target");
    }
    size_t start = storage_text_option(L, 2, "start_line", 1, 1, STORAGE_TEXT_FILE_MAX + 1);
    size_t max_lines = storage_text_option(L, 2, "max_lines", 80, 1, 1024);
    size_t max_bytes
        = storage_text_option(L, 2, "max_bytes", STORAGE_TEXT_RESULT_DEFAULT, 1024, STORAGE_TEXT_RESULT_MAX);
    const char *version = NULL;
    size_t offset = 0;
    bool resume = storage_text_resume(L, 2, path, &version, &offset);
    if (resume) {
        lua_getfield(L, 2, "start_line");
        bool specified = !lua_isnil(L, -1);
        lua_pop(L, 1);
        luaL_argcheck(L, !specified, 2, "start_line and cursor are mutually exclusive");
    }
    struct stat *info = storage_work_new(L, sizeof(*info));
    if (storage_text_stat(path, info) || !S_ISREG(info->st_mode)) {
        return storage_text_error(L, "not_file", "expected a regular text file");
    }
    storage_scope_handle_t scope = storage_scope_new(L);
    FILE *file = storage_scope_open(scope, 0, path, "rb");
    if (!file) {
        return storage_text_error(L, "open_failed", "cannot open text file");
    }
    char *work = storage_work_new(L, STORAGE_TEXT_WORK_BYTES);
    storage_sha_handle_t sha = storage_sha_new(L);
    char *actual = storage_work_new(L, STORAGE_TEXT_SHA_SIZE);
    storage_position_t *position = storage_work_new(L, sizeof(*position));
    bool text = false;
    const char *error = storage_fingerprint(L, file, sha, work, actual, offset, position, &text, NULL, 0);
    if (resume && (!error || !strcmp(error, "invalid_cursor")) && strcmp(version, actual)) {
        return storage_text_error(L, "version_conflict", "file changed; restart pagination");
    }
    if (error) {
        return storage_text_error(L, error, "cannot validate file/cursor");
    }
    if (!text) {
        return storage_text_error(L, "not_text", "file must contain valid UTF-8 without NUL");
    }
    storage_reader_handle_t reader = storage_reader_new(L, file, work);
    if (!storage_reader_seek(reader, position)) {
        return storage_text_error(L, "io_error", "cannot seek file");
    }
    char *fragment = work + STORAGE_TEXT_IO_BYTES;
    size_t length = 0;
    bool continued = false, eof = false;
    while (position->line < start) {
        if (claw_lua_runtime_stop_requested(L)) {
            return storage_text_error(L, "cancelled", "line scan cancelled");
        }
        int rc
            = storage_reader_fragment(reader, fragment, STORAGE_TEXT_FRAGMENT_MAX, &length, &continued, &eof);
        if (rc < 0) {
            return storage_text_error(L, "io_error", "cannot read line");
        }
        storage_reader_position(reader, position);
        if (!rc) {
            break;
        }
    }
    lua_createtable(L, 0, 4);
    int result = lua_gettop(L);
    lua_pushstring(L, actual);
    lua_setfield(L, result, "version");
    lua_pushboolean(L, false);
    lua_setfield(L, result, "eof");
    claw_lua_json_new_array(L);
    int lines = lua_gettop(L);
    storage_position_t *next = storage_work_new(L, sizeof(*next));
    size_t count = 0;
    for (; count < max_lines;) {
        if (claw_lua_runtime_stop_requested(L)) {
            return storage_text_error(L, "cancelled", "line scan cancelled");
        }
        storage_reader_position(reader, position);
        int rc = storage_reader_fragment(reader, fragment,
                                         max_bytes < 8192 ? max_bytes / 16 : STORAGE_TEXT_FRAGMENT_MAX, &length, &continued, &eof);
        if (rc < 0) {
            return storage_text_error(L, "io_error", "cannot read line");
        }
        if (!rc) {
            eof = true;
            break;
        }
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, (lua_Integer)position->line);
        lua_setfield(L, -2, "line");
        lua_pushinteger(L, (lua_Integer)position->column);
        lua_setfield(L, -2, "column");
        lua_pushlstring(L, fragment, length);
        lua_setfield(L, -2, "text");
        lua_pushboolean(L, continued);
        lua_setfield(L, -2, "continued");
        lua_rawseti(L, lines, (lua_Integer)count + 1);
        storage_reader_position(reader, next);
        storage_text_cursor(L, path, actual, next);
        lua_setfield(L, result, "next_cursor");
        lua_pushvalue(L, lines);
        lua_setfield(L, result, "lines");
        if (!storage_text_fits(L, result, max_bytes, 0)) {
            lua_pushnil(L);
            lua_rawseti(L, lines, (lua_Integer)count + 1);
            storage_text_cursor(L, path, actual, position);
            lua_setfield(L, result, "next_cursor");
            eof = false;
            if (!count) {
                return storage_text_error(
                           L, "result_limit", "increase max_bytes to fit the cursor and one fragment");
            }
            break;
        }
        ++count;
        if (eof) {
            break;
        }
    }
    lua_pushvalue(L, lines);
    lua_setfield(L, result, "lines");
    lua_pushboolean(L, eof);
    lua_setfield(L, result, "eof");
    if (eof) {
        lua_pushnil(L);
        lua_setfield(L, result, "next_cursor");
    }
    lua_pushvalue(L, result);
    return 1;
}
