/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include "lauxlib.h"

#define EDIT_MAX 16
#define EDIT_OLD_MAX 512
#define EDIT_NEW_MAX 2048
#define EDIT_TOTAL_MAX 8192
#define EDIT_JOURNAL "CLAW-EDIT-1\n"
typedef struct {
    const char *old_text, *new_text;
    size_t old_size, new_size, expected, matches;
} edit_t;
typedef struct {
    char original[65], replacement[65];
    char temporary[STORAGE_TEXT_PATH_MAX], backup[STORAGE_TEXT_PATH_MAX], journal[STORAGE_TEXT_PATH_MAX];
    edit_t edits[EDIT_MAX];
    size_t count, max_pattern, before, after;
} edit_state_t;

static edit_state_t *edit_state(lua_State *L, const char *path)
{
    edit_state_t *s = storage_work_new(L, sizeof(*s));
    memset(s, 0, sizeof(*s));
    snprintf(s->temporary, sizeof(s->temporary), "%s.claw-edit.new", path);
    snprintf(s->backup, sizeof(s->backup), "%s.claw-edit.bak", path);
    snprintf(s->journal, sizeof(s->journal), "%s.claw-edit.txn", path);
    return s;
}

static bool path_exists(const char *p)
{
    return access(p, F_OK) == 0;
}

static bool sync_file(FILE *f)
{
    return fflush(f) == 0 && fsync(fileno(f)) == 0;
}

static bool same_hash(lua_State *L, storage_scope_handle_t scope, const char *path, const char *expected,
                      storage_sha_handle_t hash, void *work, char *actual)
{
    FILE *f = storage_scope_open(scope, 2, path, "rb");
    if (!f) {
        return false;
    }
    bool text = false;
    const char *error = storage_fingerprint(L, f, hash, work, actual, 0, NULL, &text, NULL, 0);
    storage_scope_close(scope, 2);
    return !error && !strcmp(actual, expected);
}

/* A journal is durable before the original is renamed. Keep all evidence on ambiguity.
 * FAT does not promise POSIX atomic replacement or directory fsync durability. */
static const char *edit_recover_impl(lua_State *L, const char *path)
{
    size_t n = strlen(path);
    if (n >= STORAGE_TEXT_PATH_MAX - 20) {
        return "recovery_path_too_long";
    }
    /* Probe with lstat on hosts: recovery must never follow a forged sidecar symlink. */
    char *probe = storage_work_new(L, n + 20);
    struct stat *info = storage_work_new(L, sizeof(*info));
    const char *suffixes[] = { ".claw-edit.txn", ".claw-edit.bak", ".claw-edit.new" };
    bool present[3] = { false };
    for (unsigned i = 0; i < 3; ++i) {
        snprintf(probe, n + 20, "%s%s", path, suffixes[i]);
        if (storage_text_stat(probe, info) == 0) {
            if (!S_ISREG(info->st_mode)) {
                return "recovery_conflict";
            }
            present[i] = true;
        } else if (errno != ENOENT) {
            return "recovery_io_error";
        }
    }
    bool journal = present[0], backup = present[1], temporary = present[2];
    if (!journal && !backup && !temporary) {
        return NULL;
    }
    if (!claw_lua_runtime_path_access(L, path, true, false)) {
        return "recovery_path_denied";
    }
    if (storage_text_stat(path, info) == 0) {
        if (!S_ISREG(info->st_mode)) {
            return "recovery_conflict";
        }
    } else if (errno != ENOENT) {
        return "recovery_io_error";
    }
    edit_state_t *s = edit_state(L, path);
    if (!journal) {
        if (backup || !path_exists(path)) {
            return "recovery_conflict";
        }
        return temporary && unlink(s->temporary) ? "recovery_io_error" : NULL;
    }
    storage_scope_handle_t scope = storage_scope_new(L);
    FILE *record = storage_scope_open(scope, 0, s->journal, "rb");
    char *data = storage_work_new(L, 160);
    size_t bytes = record ? fread(data, 1, 159, record) : 0;
    data[bytes] = 0;
    storage_scope_close(scope, 0);
    size_t magic = strlen(EDIT_JOURNAL);
    if (bytes != magic + 130 || memcmp(data, EDIT_JOURNAL, magic) || data[magic + 64] != '\n'
            || data[magic + 129] != '\n') {
        return "recovery_conflict";
    }
    memcpy(s->original, data + magic, 64);
    memcpy(s->replacement, data + magic + 65, 64);
    void *work = storage_work_new(L, STORAGE_TEXT_IO_BYTES);
    char *actual = storage_work_new(L, 65);
    storage_sha_handle_t hash = storage_sha_new(L);
    bool target_new = same_hash(L, scope, path, s->replacement, hash, work, actual);
    bool target_old = !target_new && same_hash(L, scope, path, s->original, hash, work, actual);
    bool backup_old = backup && same_hash(L, scope, s->backup, s->original, hash, work, actual);
    if (!target_new && !target_old) {
        if (path_exists(path) || !backup_old) {
            return "recovery_conflict";
        }
        bool new_valid = temporary && same_hash(L, scope, s->temporary, s->replacement, hash, work, actual);
        if (rename(new_valid ? s->temporary : s->backup, path)) {
            return "recovery_io_error";
        }
        target_new = new_valid;
        backup = !new_valid ? false : backup;
    }
    if (backup && !backup_old) {
        return "recovery_conflict";
    }
    if (path_exists(s->temporary) && unlink(s->temporary)) {
        return "recovery_io_error";
    }
    if (backup && unlink(s->backup)) {
        return "recovery_io_error";
    }
    if (unlink(s->journal)) {
        return "recovery_io_error";
    }
    storage_context_changed(L);
    return NULL;
}

static int edit_recover_call(lua_State *L)
{
    luaL_checkstack(L, 32, "storage recovery resources");
    const char *error = edit_recover_impl(L, lua_tostring(L, 1));
    lua_pushlightuserdata(L, (void *)error);
    return 1;
}

const char *storage_edit_recover(lua_State *L, const char *path)
{
    /* A nested C frame releases recovery work before the caller resumes scanning. */
    lua_pushcfunction(L, edit_recover_call);
    lua_pushstring(L, path);
    lua_call(L, 1, 1);
    const char *error = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return error;
}

static void edit_options(lua_State *L, edit_state_t *s)
{
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "edits");
    luaL_checktype(L, -1, LUA_TTABLE);
    int list = lua_gettop(L);
    luaL_checkstack(L, EDIT_MAX * 3 + 8, "edit fragment roots");
    s->count = lua_rawlen(L, list);
    luaL_argcheck(L, s->count && s->count <= EDIT_MAX, 2, "edits must have 1..16 entries");
    size_t total = 0;
    for (size_t i = 0; i < s->count; ++i) {
        lua_rawgeti(L, list, (lua_Integer)i + 1);
        luaL_checktype(L, -1, LUA_TTABLE);
        int entry = lua_gettop(L);
        edit_t *e = &s->edits[i];
        lua_getfield(L, entry, "old_text");
        e->old_text = storage_text_string(L, -1, &e->old_size);
        lua_getfield(L, entry, "new_text");
        e->new_text = storage_text_string(L, -1, &e->new_size);
        luaL_argcheck(L, e->old_size && e->old_size <= EDIT_OLD_MAX && e->new_size <= EDIT_NEW_MAX, 2,
                      "edit fragment exceeds limit");
        luaL_argcheck(L,
                      storage_text_utf8(e->old_text, e->old_size) && storage_text_utf8(e->new_text, e->new_size), 2,
                      "edit fragments must be UTF-8 text");
        e->expected = storage_text_option(L, entry, "expected_matches", 1, 1, STORAGE_TEXT_FILE_MAX);
        total += e->old_size + e->new_size;
        s->max_pattern = s->max_pattern > e->old_size ? s->max_pattern : e->old_size;
        /* Keep strings rooted even when an __index metamethod generated them. */
    }
    luaL_argcheck(L, total <= EDIT_TOTAL_MAX, 2, "combined edit fragments exceed 8192 bytes");
}

static const char *emit(storage_sha_handle_t hash, FILE *output, const void *data, size_t n, size_t *bytes)
{
    if (n > STORAGE_TEXT_FILE_MAX - *bytes) {
        return "file_too_large";
    }
    if (!storage_sha_update(hash, data, n) || (output && fwrite(data, 1, n, output) != n)) {
        return "io_error";
    }
    *bytes += n;
    return NULL;
}

/* Scan every original byte, retaining max_pattern-1 bytes between reads. Detect
 * overlapping occurrences before commit; all edits refer to the same preimage. */
static const char *edit_scan(lua_State *L, edit_state_t *s, FILE *input, FILE *output, char *work,
                             storage_sha_handle_t old_hash, storage_sha_handle_t new_hash)
{
    if (fseek(input, 0, SEEK_SET) || !storage_sha_reset(old_hash) || !storage_sha_reset(new_hash)) {
        return "io_error";
    }
    for (size_t i = 0; i < s->count; ++i) {
        s->edits[i].matches = 0;
    }
    size_t used = 0, base = 0, end = 0;
    s->before = s->after = 0;
    bool eof = false;
    while (!eof || used) {
        if (claw_lua_runtime_stop_requested(L)) {
            return "cancelled";
        }
        size_t n = fread(work + used, 1, STORAGE_TEXT_IO_BYTES, input);
        if (n > STORAGE_TEXT_FILE_MAX - s->before || !storage_sha_update(old_hash, work + used, n)) {
            return "file_too_large";
        }
        s->before += n;
        used += n;
        eof = n < STORAGE_TEXT_IO_BYTES;
        if (eof && ferror(input)) {
            return "io_error";
        }
        size_t scan = eof ? used : (used >= s->max_pattern ? used - s->max_pattern + 1 : 0);
        size_t literal = 0;
        for (size_t i = 0; i < scan; ++i) {
            edit_t *match = NULL;
            for (size_t j = 0; j < s->count; ++j) {
                edit_t *e = &s->edits[j];
                if (e->old_size <= used - i && !memcmp(work + i, e->old_text, e->old_size)) {
                    if (match || base + i < end) {
                        return "overlapping_edits";
                    }
                    match = e;
                }
            }
            if (match) {
                const char *error = emit(new_hash, output, work + literal, i - literal, &s->after);
                if (error) {
                    return error;
                }
                error = emit(new_hash, output, match->new_text, match->new_size, &s->after);
                if (error) {
                    return error;
                }
                ++match->matches;
                end = base + i + match->old_size;
                literal = i + 1;
            } else if (base + i < end) {
                if (i > literal) {
                    const char *error = emit(new_hash, output, work + literal, i - literal, &s->after);
                    if (error) {
                        return error;
                    }
                }
                literal = i + 1;
            }
        }
        const char *error = emit(new_hash, output, work + literal, scan - literal, &s->after);
        if (error) {
            return error;
        }
        memmove(work, work + scan, used - scan);
        used -= scan;
        base += scan;
    }
    for (size_t i = 0; i < s->count; ++i) {
        if (s->edits[i].matches != s->edits[i].expected) {
            return "match_count";
        }
    }
    if (!storage_sha_finish(old_hash, s->original) || !storage_sha_finish(new_hash, s->replacement)) {
        return "hash_failed";
    }
    return NULL;
}

int storage_edit_file(lua_State *L)
{
    lua_settop(L, 2);
    luaL_checkstack(L, 96, "storage call resources");
    const char *path = storage_text_path(L, 1, true, false);
    const char *recovery_error = storage_edit_recover(L, path);
    if (recovery_error) {
        return storage_text_error(L, recovery_error, "cannot recover edit target");
    }
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "expected_version");
    size_t version_size;
    const char *version = storage_text_string(L, -1, &version_size);
    luaL_argcheck(L, version_size == 64, 2, "expected_version must be a read_lines SHA256 version");
    edit_state_t *s = edit_state(L, path);
    edit_options(L, s);
    bool dry = storage_text_boolean(L, 2, "dry_run", false);
    struct stat *info = storage_work_new(L, sizeof(*info));
    if (storage_text_stat(path, info) || !S_ISREG(info->st_mode)) {
        return storage_text_error(L, "not_file", "expected a regular text file");
    }
    storage_scope_handle_t scope = storage_scope_new(L);
    FILE *input = storage_scope_open(scope, 0, path, "rb");
    if (!input) {
        return storage_text_error(L, "open_failed", "cannot open edit target");
    }
    char *work = storage_work_new(L, STORAGE_TEXT_WORK_BYTES);
    storage_sha_handle_t old_hash = storage_sha_new(L), new_hash = storage_sha_new(L);
    bool text = false;
    const char *error = storage_fingerprint(L, input, old_hash, work, s->original, 0, NULL, &text, NULL, 0);
    if (error) {
        return storage_text_error(L, error, "cannot validate edit target");
    }
    if (strcmp(version, s->original)) {
        return storage_text_error(L, "version_conflict", "file changed; read it again before editing");
    }
    if (!text) {
        return storage_text_error(L, "not_text", "edit target must be UTF-8 without NUL");
    }
    error = edit_scan(L, s, input, NULL, work, old_hash, new_hash);
    if (error) {
        return storage_text_error(L, error, "edit validation failed; original is unchanged");
    }
    if (strcmp(version, s->original)) {
        return storage_text_error(L, "version_conflict", "file changed during validation");
    }
    /* Allocate the complete receipt before the first target rename. */
    lua_createtable(L, 0, 8);
    int result = lua_gettop(L);
    lua_pushboolean(L, !dry);
    lua_setfield(L, result, "applied");
    lua_pushboolean(L, dry);
    lua_setfield(L, result, "dry_run");
    lua_pushstring(L, s->original);
    lua_setfield(L, result, "previous_version");
    lua_pushstring(L, s->replacement);
    lua_setfield(L, result, "version");
    lua_pushinteger(L, (lua_Integer)s->before);
    lua_setfield(L, result, "bytes_before");
    lua_pushinteger(L, (lua_Integer)s->after);
    lua_setfield(L, result, "bytes_after");
    lua_pushboolean(L, false);
    lua_setfield(L, result, "cleanup_pending");
    lua_createtable(L, (int)s->count, 0);
    for (size_t i = 0; i < s->count; ++i) {
        lua_pushinteger(L, (lua_Integer)s->edits[i].matches);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, result, "matches");
    if (dry) {
        lua_pushvalue(L, result);
        return 1;
    }
    FILE *output = storage_scope_open(scope, 1, s->temporary, "wx");
    if (!output) {
        return storage_text_error(L, "temporary_failed", "cannot exclusively create edit temporary file");
    }
    char *expected_new = storage_work_new(L, 65);
    memcpy(expected_new, s->replacement, 65);
    error = edit_scan(L, s, input, output, work, old_hash, new_hash);
    if (!error && (strcmp(s->original, version) || strcmp(s->replacement, expected_new))) {
        error = "version_conflict";
    }
    if (!error && !sync_file(output)) {
        error = "io_error";
    }
    if (!storage_scope_finish(scope, 1) && !error) {
        error = "io_error";
    }
    storage_scope_close(scope, 0);
    if (!error && claw_lua_runtime_stop_requested(L)) {
        error = "cancelled";
    }
    if (error) {
        unlink(s->temporary);
        return storage_text_error(L, error, "edit preparation failed; original is unchanged");
    }
    FILE *journal = storage_scope_open(scope, 1, s->journal, "wx");
    if (!journal) {
        unlink(s->temporary);
        return storage_text_error(L, "journal_failed", "cannot create recovery journal");
    }
    bool recorded
        = fprintf(journal, EDIT_JOURNAL "%s\n%s\n", s->original, s->replacement) > 0 && sync_file(journal);
    if (!storage_scope_finish(scope, 1)) {
        recorded = false;
    }
    if (!recorded) {
        unlink(s->journal);
        unlink(s->temporary);
        return storage_text_error(L, "journal_failed", "cannot persist recovery journal");
    }
    storage_context_changed(L);
    if (rename(path, s->backup)) {
        return storage_text_error(L, "commit_failed", "original rename failed; recovery files retained");
    }
    if (rename(s->temporary, path)) {
        bool restored = rename(s->backup, path) == 0;
        return storage_text_error(L, restored ? "commit_failed" : "recovery_required",
                                  "replacement failed; recovery files retained");
    }
    bool pending = unlink(s->backup) != 0;
    if (!pending) {
        pending = unlink(s->journal) != 0;
    }
    lua_pushboolean(L, pending);
    lua_setfield(L, result, "cleanup_pending");
    lua_pushvalue(L, result);
    return 1;
}
