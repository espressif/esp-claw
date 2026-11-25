/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <errno.h>
#include <string.h>
#include "lauxlib.h"
#include "claw_lua_value.h"
#include "esp_timer.h"

#define GREP_FILES_DEFAULT 128
#define GREP_ENTRIES_MAX 65536
#define GREP_SCAN_DEFAULT (1024 * 1024)
#define GREP_SCAN_MAX (16 * 1024 * 1024)
#define GREP_GLOBS_MAX 16
#define GREP_GLOB_MAX 128

typedef struct {
    char directory[STORAGE_TEXT_PATH_MAX], file[STORAGE_TEXT_PATH_MAX], version[65], key[65];
    size_t lengths[STORAGE_TEXT_DEPTH_MAX + 1], indices[STORAGE_TEXT_DEPTH_MAX + 1];
    DIR *directories[STORAGE_TEXT_DEPTH_MAX + 1];
    const char *globs[GREP_GLOBS_MAX], *query, *root;
    size_t glob_count, query_size, root_size, depth, max_depth;
    size_t files, entries, scanned, max_files, max_entries, max_scan, max_matches, max_bytes, context,
           last_line, carry;
    size_t skipped_binary, skipped_hidden, required_scan;
    bool recursive, hidden, pending, blocked;
    int64_t deadline;
    storage_position_t position, context_saved, context_scan;
} grep_state_t;
static bool glob(const char *p, const char *s)
{
    const char *star = NULL, *retry = NULL;
    while (*s) {
        if (*p == '?' || *p == *s) {
            ++p;
            ++s;
        } else if (*p == '*') {
            star = p++;
            retry = s;
        } else if (star) {
            p = star + 1;
            s = ++retry;
        } else {
            return false;
        }
    }
    while (*p == '*') {
        ++p;
    }
    return !*p;
}

static bool included(grep_state_t *s, const char *name)
{
    if (!s->glob_count) {
        return true;
    }
    for (size_t i = 0; i < s->glob_count; ++i) {
        if (glob(s->globs[i], name)) {
            return true;
        }
    }
    return false;
}

static const char *grep_limit(lua_State *L, grep_state_t *s)
{
    if (claw_lua_runtime_stop_requested(L)) {
        return "cancelled";
    }
    if (esp_timer_get_time() >= s->deadline) {
        return "time_limit";
    }
    if (s->max_scan - s->scanned < STORAGE_TEXT_IO_BYTES) {
        return "scan_limit";
    }
    return NULL;
}

static void cursor(lua_State *L, grep_state_t *s, int result)
{
    lua_createtable(L, 0, 13);
    int c = lua_gettop(L);
#define STRING_FIELD(name, value)                                                                            \
    lua_pushstring(L, value);                                                                                \
    lua_setfield(L, c, name)
#define INT_FIELD(name, value)                                                                               \
    lua_pushinteger(L, (lua_Integer)(value));                                                                \
    lua_setfield(L, c, name)
    STRING_FIELD("root", s->root);
    STRING_FIELD("key", s->key);
    STRING_FIELD("directory", s->directory);
    INT_FIELD("epoch", storage_context_epoch(L));
    INT_FIELD("generation", storage_context_generation(L));
    lua_createtable(L, (int)s->depth + 1, 0);
    for (size_t i = 0; i <= s->depth; ++i) {
        lua_pushinteger(L, (lua_Integer)s->indices[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, c, "indices");
    if (s->pending) {
        storage_text_cursor(L, s->file, s->version, &s->position);
        lua_setfield(L, c, "file");
        INT_FIELD("last_line", s->last_line);
    }
    lua_setfield(L, result, "next_cursor");
#undef STRING_FIELD
#undef INT_FIELD
}

static void options(lua_State *L, grep_state_t *s, storage_sha_handle_t hash)
{
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "query");
    s->query = storage_text_string(L, -1, &s->query_size);
    luaL_argcheck(L,
                  s->query_size && s->query_size <= STORAGE_TEXT_QUERY_MAX && storage_text_utf8(s->query, s->query_size)
                  && !strpbrk(s->query, "\r\n"),
                  2, "query must be 1..256 UTF-8 bytes without newline");
    s->recursive = storage_text_boolean(L, 2, "recursive", true);
    s->hidden = storage_text_boolean(L, 2, "include_hidden", false);
    s->context = storage_text_option(L, 2, "context_lines", 2, 0, STORAGE_TEXT_CONTEXT_MAX);
    s->max_depth = storage_text_option(L, 2, "max_depth", STORAGE_TEXT_DEPTH_MAX, 0, STORAGE_TEXT_DEPTH_MAX);
    s->max_files = storage_text_option(L, 2, "max_files", GREP_FILES_DEFAULT, 1, 1024);
    s->max_entries = storage_text_option(L, 2, "max_entries", 4096, 1, GREP_ENTRIES_MAX);
    s->max_scan = storage_text_option(L, 2, "max_scan_bytes", GREP_SCAN_DEFAULT, 8192, GREP_SCAN_MAX);
    s->max_matches = storage_text_option(L, 2, "max_matches", 50, 1, 1024);
    s->max_bytes
        = storage_text_option(L, 2, "max_bytes", STORAGE_TEXT_RESULT_DEFAULT, 1024, STORAGE_TEXT_RESULT_MAX);
    s->deadline = esp_timer_get_time() + (int64_t)storage_text_option(L, 2, "max_ms", 1000, 1, 5000) * 1000;
    lua_getfield(L, 2, "include");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        int list = lua_gettop(L);
        s->glob_count = lua_rawlen(L, list);
        luaL_argcheck(L, s->glob_count <= GREP_GLOBS_MAX, 2, "at most 16 basename globs");
        for (size_t i = 0; i < s->glob_count; ++i) {
            lua_rawgeti(L, list, (lua_Integer)i + 1);
            size_t n;
            s->globs[i] = storage_text_string(L, -1, &n);
            luaL_argcheck(L, n && n <= GREP_GLOB_MAX && !strchr(s->globs[i], '/'), 2,
                          "include accepts basename globs of at most 128 bytes");
        }
    }
    if (!storage_sha_reset(hash)) {
        luaL_error(L, "SHA256 initialization failed");
    }
    if (!storage_sha_update(hash, s->root, s->root_size + 1)
            || !storage_sha_update(hash, s->query, s->query_size + 1)) {
        luaL_error(L, "SHA256 failed");
    }
    for (size_t i = 0; i < s->glob_count; ++i) {
        if (!storage_sha_update(hash, s->globs[i], strlen(s->globs[i]) + 1)) {
            luaL_error(L, "SHA256 failed");
        }
    }
    unsigned char config[] = { s->recursive, s->hidden, (unsigned char)s->context };
    if (!storage_sha_update(hash, config, sizeof(config))) {
        luaL_error(L, "SHA256 failed");
    }
    if (!storage_sha_finish(hash, s->key)) {
        luaL_error(L, "SHA256 failed");
    }
}

static bool equal_field(lua_State *L, int i, const char *key, const char *value)
{
    lua_getfield(L, i, key);
    bool equal = lua_type(L, -1) == LUA_TSTRING && !strcmp(lua_tostring(L, -1), value);
    lua_pop(L, 1);
    return equal;
}

static const char *restore(lua_State *L, grep_state_t *s, storage_scope_handle_t scope)
{
    memcpy(s->directory, s->root, s->root_size + 1);
    lua_getfield(L, 2, "cursor");
    int c = lua_gettop(L);
    bool resume = !lua_isnil(L, c);
    if (resume) {
        luaL_checktype(L, c, LUA_TTABLE);
        if (!equal_field(L, c, "root", s->root) || !equal_field(L, c, "key", s->key)) {
            return "invalid_cursor";
        }
        if (storage_text_option(L, c, "epoch", 0, 0, UINT32_MAX) != storage_context_epoch(L)
                || storage_text_option(L, c, "generation", 0, 0, UINT32_MAX) != storage_context_generation(L)) {
            return "stale_cursor";
        }
        lua_getfield(L, c, "directory");
        size_t n;
        const char *p = storage_text_string(L, -1, &n);
        if (n >= sizeof(s->directory) || strncmp(p, s->root, s->root_size)
                || (n > s->root_size && p[s->root_size] != '/')
                || !claw_lua_runtime_path_access(L, p, false, false)) {
            return "invalid_cursor";
        }
        memcpy(s->directory, p, n + 1);
        lua_pop(L, 1);
        lua_getfield(L, c, "file");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            int f = lua_gettop(L);
            lua_getfield(L, f, "path");
            p = storage_text_string(L, -1, &n);
            if (n >= sizeof(s->file) || strncmp(p, s->directory, strlen(s->directory))
                    || p[strlen(s->directory)] != '/' || strchr(p + strlen(s->directory) + 1, '/')
                    || !claw_lua_runtime_path_access(L, p, false, false) || storage_text_internal(p)) {
                return "invalid_cursor";
            }
            memcpy(s->file, p, n + 1);
            lua_pop(L, 1);
            lua_getfield(L, f, "version");
            p = storage_text_string(L, -1, &n);
            if (n != 64 && n != 0) {
                return "invalid_cursor";
            }
            memcpy(s->version, p, n + 1);
            lua_pop(L, 1);
            s->position.offset = storage_text_option(L, f, "offset", 0, 0, STORAGE_TEXT_FILE_MAX);
            s->last_line = storage_text_option(L, c, "last_line", 0, 0, STORAGE_TEXT_FILE_MAX);
            s->pending = true;
        }
        lua_pop(L, 1);
    }
    size_t n = strlen(s->directory);
    s->lengths[0] = s->root_size;
    for (size_t i = s->root_size; i < n; ++i) {
        if (s->directory[i] == '/') {
            if (++s->depth > STORAGE_TEXT_DEPTH_MAX) {
                return "invalid_cursor";
            }
            s->lengths[s->depth] = i + 1 + strcspn(s->directory + i + 1, "/");
        }
    }
    if (resume) {
        lua_getfield(L, c, "indices");
        luaL_checktype(L, -1, LUA_TTABLE);
    }
    for (size_t i = 0; i <= s->depth; ++i) {
        char saved = s->directory[s->lengths[i]];
        s->directory[s->lengths[i]] = 0;
        struct stat *info = storage_work_new(L, sizeof(*info));
        bool dir = storage_text_stat(s->directory, info) == 0 && S_ISDIR(info->st_mode);
        s->directories[i] = dir ? storage_scope_opendir(scope, (unsigned)i, s->directory) : NULL;
        s->directory[s->lengths[i]] = saved;
        if (!s->directories[i]) {
            return "directory_changed";
        }
        if (resume) {
            /* indices table is below the scope/stat guard: refer to cursor field again. */
            lua_getfield(L, c, "indices");
            lua_rawgeti(L, -1, (lua_Integer)i + 1);
            lua_Integer index = luaL_checkinteger(L, -1);
            lua_pop(L, 2);
            if (index < 0 || index > GREP_ENTRIES_MAX) {
                return "invalid_cursor";
            }
            s->indices[i] = (size_t)index;
            for (size_t j = 0; j < (size_t)index; ++j) {
                if (claw_lua_runtime_stop_requested(L)) {
                    return "cancelled";
                }
                if (esp_timer_get_time() >= s->deadline) {
                    return "time_limit";
                }
                if (!readdir(s->directories[i])) {
                    return "directory_changed";
                }
            }
        }
    }
    return NULL;
}

/* Native directory order, bounded DFS. The cursor stores per-directory entry indices. */
static const char *next_file(
    lua_State *L, grep_state_t *s, storage_scope_handle_t scope, bool *finished, struct stat *info)
{
    while (true) {
        const char *limit = grep_limit(L, s);
        if (limit) {
            return limit;
        }
        if (s->entries >= s->max_entries) {
            return "entry_limit";
        }
        errno = 0;
        struct dirent *entry = readdir(s->directories[s->depth]);
        if (!entry) {
            if (errno) {
                return "io_error";
            }
            if (!s->depth) {
                *finished = true;
                return NULL;
            }
            storage_scope_closedir(scope, (unsigned)s->depth);
            --s->depth;
            s->directory[s->lengths[s->depth]] = 0;
            continue;
        }
        ++s->indices[s->depth];
        ++s->entries;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        if (entry->d_name[0] == '.' && !s->hidden) {
            ++s->skipped_hidden;
            continue;
        }
        if (storage_text_internal(entry->d_name)) {
            size_t parent = strlen(s->directory), name = strlen(entry->d_name);
            if (name >= STORAGE_EDIT_SUFFIX_BYTES && parent + name + 2 < sizeof(s->file)) {
                memcpy(s->file, s->directory, parent);
                s->file[parent] = '/';
                memcpy(s->file + parent + 1, entry->d_name, name - STORAGE_EDIT_SUFFIX_BYTES);
                s->file[parent + 1 + name - STORAGE_EDIT_SUFFIX_BYTES] = 0;
                if (included(s, s->file + parent + 1)
                        && claw_lua_runtime_path_access(L, s->file, true, false)) {
                    --s->indices[s->depth];
                    s->blocked = true;
                    return "recovery_required";
                }
            }
            continue;
        }
        size_t parent = strlen(s->directory), name = strlen(entry->d_name);
        if (parent + name + 2 >= sizeof(s->file)) {
            --s->indices[s->depth];
            return "path_limit";
        }
        memcpy(s->file, s->directory, parent);
        s->file[parent] = '/';
        memcpy(s->file + parent + 1, entry->d_name, name + 1);
        if (!claw_lua_runtime_path_access(L, s->file, false, false)) {
            continue;
        }
        if (storage_text_stat(s->file, info)) {
            --s->indices[s->depth];
            return "io_error";
        }
        if (S_ISDIR(info->st_mode) && s->recursive) {
            if (s->depth == s->max_depth) {
                --s->indices[s->depth];
                return "depth_limit";
            }
            ++s->depth;
            s->indices[s->depth] = 0;
            strcpy(s->directory, s->file);
            s->lengths[s->depth] = strlen(s->directory);
            s->directories[s->depth] = storage_scope_opendir(scope, (unsigned)s->depth, s->directory);
            if (!s->directories[s->depth]) {
                return "io_error";
            }
        } else if (S_ISREG(info->st_mode) && included(s, entry->d_name)) {
            s->pending = true;
            s->version[0] = 0;
            s->position = (storage_position_t) {
                .line = 1, .column = 1, .previous_count = 1
            };
            s->last_line = 0;
            return NULL;
        }
    }
}

static bool context(lua_State *L, grep_state_t *s, storage_reader_handle_t reader,
                    const storage_position_t *mark, char *fragment, int match)
{
    storage_position_t *pos = &s->context_saved;
    storage_reader_position(reader, pos); /* restored after context reads */
    lua_pushliteral(L, "");
    lua_setfield(L, match, "snippet");
    lua_pushboolean(L, true);
    lua_setfield(L, match, "truncated");
    claw_lua_json_new_array(L);
    lua_setfield(L, match, "after");
    storage_position_t *scan = &s->context_scan;
    *scan = *mark;
    size_t count = mark->previous_count > 0 ? mark->previous_count - 1 : 0;
    if (count > s->context) {
        count = s->context;
    }
    scan->offset = mark->previous[mark->previous_count - 1 - count];
    scan->line = mark->line - count;
    scan->column = 1;
    if (!storage_reader_seek(reader, scan)) {
        return false;
    }
    claw_lua_json_new_array(L);
    int before = lua_gettop(L);
    size_t index = 0;
    bool after = false, truncated = false;
    for (size_t steps = 0; steps < 32; ++steps) {
        if (grep_limit(L, s)) {
            truncated = true;
            break;
        }
        storage_reader_position(reader, scan);
        size_t length;
        bool continued, eof;
        size_t previous_bytes = storage_reader_bytes(reader);
        int rc = storage_reader_fragment(
                     reader, fragment, STORAGE_TEXT_CONTEXT_BYTES, &length, &continued, &eof);
        s->scanned += storage_reader_bytes(reader) - previous_bytes;
        if (rc <= 0) {
            if (rc < 0) {
                truncated = true;
            }
            break;
        }
        if (scan->column == 1) {
            if (scan->line == mark->line) {
                lua_pushlstring(L, fragment, length);
                lua_setfield(L, match, "snippet");
                lua_pushboolean(L, continued);
                lua_setfield(L, match, "truncated");
            } else {
                if (scan->line > mark->line && !after) {
                    lua_setfield(L, match, "before");
                    claw_lua_json_new_array(L);
                    before = lua_gettop(L);
                    after = true;
                    index = 0;
                }
                if (scan->line > mark->line + s->context) {
                    break;
                }
                lua_createtable(L, 0, 3);
                lua_pushinteger(L, (lua_Integer)scan->line);
                lua_setfield(L, -2, "line");
                lua_pushlstring(L, fragment, length);
                lua_setfield(L, -2, "text");
                lua_pushboolean(L, continued);
                lua_setfield(L, -2, "truncated");
                lua_rawseti(L, before, (lua_Integer)++index);
            }
        }
        if (eof) {
            break;
        }
        if (steps == 31) {
            truncated = true;
        }
    }
    lua_setfield(L, match, after ? "after" : "before");
    lua_pushboolean(L, truncated);
    lua_setfield(L, match, "context_truncated");
    return storage_reader_seek(reader, pos);
}

int storage_grep_files(lua_State *L)
{
    lua_settop(L, 2);
    luaL_checkstack(L, 64, "storage call resources");
    const char *root = storage_text_path(L, 1, false, false);
    const char *recovery_error = storage_edit_recover(L, root);
    if (recovery_error) {
        return storage_text_error(L, recovery_error, "cannot recover edit target");
    }
    grep_state_t *s = storage_work_new(L, sizeof(*s));
    memset(s, 0, sizeof(*s));
    s->root = root;
    s->root_size = strlen(root);
    storage_sha_handle_t hash = storage_sha_new(L);
    options(L, s, hash);
    storage_scope_handle_t scope = storage_scope_new(L);
    const char *error = restore(L, s, scope);
    if (error) {
        if (!strcmp(error, "time_limit") || !strcmp(error, "cancelled")) {
            lua_createtable(L, 0, 4);
            int result = lua_gettop(L);
            claw_lua_json_new_array(L);
            lua_setfield(L, result, "matches");
            lua_pushboolean(L, false);
            lua_setfield(L, result, "complete");
            lua_pushstring(L, error);
            lua_setfield(L, result, "reason");
            lua_getfield(L, 2, "cursor");
            lua_setfield(L, result, "next_cursor");
            if (!storage_text_fits(L, result, s->max_bytes, 0)) {
                return storage_text_error(L, "result_limit", "search cursor exceeds max_bytes");
            }
            return 1;
        }
        return storage_text_error(L, error, "cannot resume directory traversal");
    }
    char *work = storage_work_new(L, STORAGE_TEXT_WORK_BYTES), *fragment = work + 4096, *window = work + 5120;
    struct stat *info = storage_work_new(L, sizeof(*info));
    storage_position_t *mark = storage_work_new(L, sizeof(*mark));
    lua_createtable(L, 0, 8);
    int result = lua_gettop(L);
    lua_pushboolean(L, false);
    lua_setfield(L, result, "complete");
    claw_lua_json_new_array(L);
    int matches = lua_gettop(L);
    size_t count = 0;
    bool finished = false;
    char *version = storage_work_new(L, 65);
    storage_reader_handle_t reader = storage_reader_new(L, NULL, work);
    while (!error && !finished) {
        if ((error = grep_limit(L, s))) {
            break;
        }
        if (!s->pending) {
            error = next_file(L, s, scope, &finished, info);
        }
        if (error || finished) {
            break;
        }
        if (s->files >= s->max_files) {
            error = "file_limit";
            break;
        }
        if (storage_text_stat(s->file, info) || !S_ISREG(info->st_mode)) {
            error = "file_changed";
            break;
        }
        if (info->st_size < 0 || info->st_size > STORAGE_TEXT_FILE_MAX) {
            error = "file_too_large";
            break;
        }
        s->required_scan = (size_t)info->st_size + 2 * STORAGE_TEXT_IO_BYTES;
        if (s->required_scan > s->max_scan - s->scanned) {
            error = "scan_limit";
            break;
        }
        const char *recovery = storage_edit_recover(L, s->file);
        if (recovery) {
            error = recovery;
            break;
        }
        FILE *file = storage_scope_open(scope, 0, s->file, "rb");
        if (!file) {
            error = "open_failed";
            break;
        }
        ++s->files;
        bool text = false;
        size_t offset = s->position.offset;
        *mark = s->position;
        error = storage_fingerprint(
                    L, file, hash, work, version, offset, &s->position, &text, &s->scanned, s->deadline);
        if (error) {
            s->position = *mark;
            break;
        }
        if (s->version[0] && strcmp(s->version, version)) {
            error = "version_conflict";
            break;
        }
        strcpy(s->version, version);
        if (!text) {
            ++s->skipped_binary;
            s->pending = false;
            storage_scope_close(scope, 0);
            continue;
        }
        storage_reader_file(reader, file);
        if (!storage_reader_seek(reader, &s->position)) {
            error = "io_error";
            break;
        }
        /* Restore the query overlap at a continuation inside a long logical line. */
        s->carry = 0;
        if (offset && s->position.column > 1) {
            size_t start = offset > s->query_size + 3 ? offset - s->query_size - 3 : 0;
            if (fseek(file, (long)start, SEEK_SET)) {
                error = "io_error";
                break;
            }
            size_t n = fread(window, 1, offset - start, file);
            s->scanned += n;
            size_t begin = 0;
            while (begin < n && ((unsigned char)window[begin] & 0xc0) == 0x80) {
                ++begin;
            }
            for (size_t i = begin; i < n; ++i) {
                if (window[i] == '\n') {
                    begin = i + 1;
                }
            }
            s->carry = n - begin;
            memmove(window, window + begin, s->carry);
            storage_reader_seek(reader, &s->position);
        }
        bool eof = false;
        while (!error && !eof) {
            if ((error = grep_limit(L, s))) {
                break;
            }
            storage_reader_position(reader, mark);
            size_t length;
            bool continued;
            size_t bytes = storage_reader_bytes(reader);
            int rc = storage_reader_fragment(
                         reader, fragment, STORAGE_TEXT_FRAGMENT_MAX, &length, &continued, &eof);
            s->scanned += storage_reader_bytes(reader) - bytes;
            if (rc < 0) {
                error = "io_error";
                break;
            }
            if (!rc) {
                break;
            }
            memcpy(window + s->carry, fragment, length);
            size_t size = s->carry + length;
            char *found = NULL;
            if (mark->line != s->last_line) {
                for (size_t i = 0; i + s->query_size <= size; ++i) {
                    if (!memcmp(window + i, s->query, s->query_size)) {
                        found = window + i;
                        break;
                    }
                }
            }
            storage_reader_position(reader, &s->position);
            if (found) {
                lua_createtable(L, 0, 8);
                int m = lua_gettop(L);
                lua_pushstring(L, s->file);
                lua_setfield(L, m, "path");
                lua_pushstring(L, s->version);
                lua_setfield(L, m, "version");
                lua_pushinteger(L, (lua_Integer)mark->line);
                lua_setfield(L, m, "line");
                size_t column = mark->column;
                for (size_t i = 0; i < s->carry; ++i) {
                    if (((unsigned char)window[i] & 0xc0) != 0x80) {
                        --column;
                    }
                }
                for (char *p = window; p < found; ++p) {
                    if (((unsigned char) * p & 0xc0) != 0x80) {
                        ++column;
                    }
                }
                lua_pushinteger(L, (lua_Integer)column);
                lua_setfield(L, m, "column");
                if (!context(L, s, reader, mark, fragment, m)) {
                    s->position = *mark;
                    error = "io_error";
                    break;
                }
                lua_rawseti(L, matches, (lua_Integer)count + 1);
                lua_pushvalue(L, matches);
                lua_setfield(L, result, "matches");
                cursor(L, s, result);
                if (!storage_text_fits(L, result, s->max_bytes, 256)) {
                    lua_pushnil(L);
                    lua_rawseti(L, matches, (lua_Integer)count + 1);
                    s->position = *mark;
                    error = "result_limit";
                    break;
                }
                s->last_line = mark->line;
                ++count;
                if (count >= s->max_matches) {
                    error = "match_limit";
                    break;
                }
            }
            if (continued) {
                size_t begin = size > s->query_size + 3 ? size - s->query_size - 3 : 0;
                while (begin < size && ((unsigned char)window[begin] & 0xc0) == 0x80) {
                    ++begin;
                }
                s->carry = size - begin;
                memmove(window, window + begin, s->carry);
            } else {
                s->carry = 0;
            }
        }
        if (!error) {
            s->pending = false;
        }
        storage_scope_close(scope, 0);
    }
    lua_pushvalue(L, matches);
    lua_setfield(L, result, "matches");
    lua_pushboolean(L, finished);
    lua_setfield(L, result, "complete");
    if (!finished) {
        lua_pushstring(L, error ? error : "incomplete");
        lua_setfield(L, result, "reason");
        cursor(L, s, result);
    } else {
        lua_pushnil(L);
        lua_setfield(L, result, "next_cursor");
    }
#define METRIC(name, value)                                                                                  \
    lua_pushinteger(L, (lua_Integer)(value));                                                                \
    lua_setfield(L, result, name)
    METRIC("scanned_bytes", s->scanned);
    METRIC("files_scanned", s->files);
    METRIC("skipped_binary", s->skipped_binary);
    METRIC("skipped_hidden", s->skipped_hidden);
    if (s->blocked) {
        lua_pushstring(L, s->file);
        lua_setfield(L, result, "blocked_path");
    }
    if (error && !strcmp(error, "scan_limit")) {
        METRIC("required_scan_bytes", s->required_scan);
    }
#undef METRIC
    if (!storage_text_fits(L, result, s->max_bytes, 0)) {
        return storage_text_error(L, "result_limit", "increase max_bytes to fit search metadata and cursor");
    }
    lua_pushvalue(L, result);
    return 1;
}
