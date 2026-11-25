/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_storage.h"
#include "storage_text.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lauxlib.h"
#include "claw_lua_module.h"
#include "claw_paths.h"
#include "nvs.h"
#include "claw_lua_value.h"
#include <limits.h>
#include <inttypes.h>

#define LUA_STORAGE_NVS_NAMESPACE "lua_apps"
#define LUA_STORAGE_SETTING_MAX_SIZE 4096

/* The writable data root is owned by claw_paths; resolve it on each call so the
 * module always sees the current mount point (flash partition or SD card). */
static const char *lua_module_storage_base_path(void)
{
    return claw_paths_get(CLAW_PATH_DATA);
}

static int lua_module_storage_get_root_dir(lua_State *L)
{
    const char *base_path = lua_module_storage_base_path();

    if (!base_path || !base_path[0]) {
        return luaL_error(L, "storage root is not configured");
    }
    lua_pushstring(L, base_path);
    return 1;
}

#define STORAGE_READ_MAX_BYTES (256 * 1024)
#define STORAGE_COPY_CHUNK_BYTES 4096
#define STORAGE_LIST_MAX_ENTRIES 1024
#define STORAGE_GUARD_MT "storage.resources"

typedef struct {
    FILE *file;
    DIR *directory;
} storage_guard_t;

static int storage_guard_close(lua_State *L)
{
    storage_guard_t *guard = lua_touserdata(L, 1);
    if (guard->file) {
        fclose(guard->file);
        guard->file = NULL;
    }
    if (guard->directory) {
        closedir(guard->directory);
        guard->directory = NULL;
    }
    return 0;
}

static storage_guard_t *storage_guard_new(lua_State *L)
{
    if (luaL_newmetatable(L, STORAGE_GUARD_MT)) {
        lua_pushcfunction(L, storage_guard_close); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, storage_guard_close); lua_setfield(L, -2, "__close");
    }
    storage_guard_t *guard = lua_newuserdatauv(L, sizeof(*guard), 0);
    *guard = (storage_guard_t) {
        0
    };
    lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2);
    lua_toclose(L, -1);
    return guard;
}

static const char *storage_path(lua_State *L, int index, bool write, bool recursive)
{
    const char *path = storage_text_path(L, index, write, recursive);
    const char *error = storage_edit_recover(L, path);
    if (error) {
        luaL_error(L, "%s", error);
    }
    return path;
}

static size_t storage_option(lua_State *L, int index, const char *name, size_t fallback, size_t maximum)
{
    if (lua_isnoneornil(L, index)) {
        return fallback;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_getfield(L, index, name);
    lua_Integer value = lua_isnil(L, -1) ? (lua_Integer)fallback : luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    luaL_argcheck(L, value >= 0 && (uint64_t)value <= maximum, index, "option is outside its supported range");
    return (size_t)value;
}

static const char *lua_module_storage_stat_type(mode_t mode)
{
    if (S_ISDIR(mode)) {
        return "dir";
    }
    if (S_ISREG(mode)) {
        return "file";
    }
    return "other";
}

static void storage_push_size(lua_State *L, uint64_t value);

static void lua_module_storage_push_stat_table(lua_State *L, const char *name, const struct stat *st)
{
    lua_newtable(L);
    if (name) {
        lua_pushstring(L, name);
        lua_setfield(L, -2, "name");
    }
    lua_pushstring(L, lua_module_storage_stat_type(st->st_mode));
    lua_setfield(L, -2, "type");
    storage_push_size(L, (uint64_t)st->st_size);
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, (lua_Integer)st->st_mtime);
    lua_setfield(L, -2, "mtime");
    lua_pushinteger(L, (lua_Integer)st->st_mode);
    lua_setfield(L, -2, "mode");
}

static int lua_module_storage_join_path(lua_State *L)
{
    int argc = lua_gettop(L);
    luaL_Buffer buf;
    bool wrote = false;
    bool ends_with_slash = false;

    luaL_buffinit(L, &buf);

    for (int i = 1; i <= argc; i++) {
        size_t len = 0;
        size_t start = 0;
        size_t end = 0;
        const char *part = luaL_checklstring(L, i, &len);

        if (len == 0) {
            continue;
        }

        end = len;
        if (wrote) {
            while (start < end && part[start] == '/') {
                start++;
            }
        }
        while (end > start + 1 && part[end - 1] == '/') {
            end--;
        }
        if (end <= start) {
            continue;
        }

        if (wrote && !ends_with_slash) {
            luaL_addchar(&buf, '/');
        }
        luaL_addlstring(&buf, part + start, end - start);
        wrote = true;
        ends_with_slash = part[end - 1] == '/';
    }

    luaL_pushresult(&buf);
    return 1;
}

static int lua_module_storage_exists(lua_State *L)
{
    const char *path = storage_path(L, 1, false, false);
    struct stat st;

    lua_pushboolean(L, stat(path, &st) == 0);
    return 1;
}

static const char *storage_error_code(int error)
{
    switch (error) {
    case ENOENT: return "ENOENT";
    case ENOTDIR: return "ENOTDIR";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case EIO: return "EIO";
    case ENOSPC: return "ENOSPC";
    case ENOTEMPTY: return "ENOTEMPTY";
    case EEXIST: return "EEXIST";
    case ENOMEM: return "ENOMEM";
    case EINVAL: return "EINVAL";
    case ELOOP: return "ELOOP";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case EROFS: return "EROFS";
    case EBUSY: return "EBUSY";
    default: return "UNKNOWN";
    }
}

static void storage_push_error(lua_State *L, const char *operation, const char *path, int error)
{
    lua_newtable(L);
    lua_pushstring(L, storage_error_code(error));
    lua_setfield(L, -2, "code");
    lua_pushinteger(L, error);
    lua_setfield(L, -2, "errno");
    lua_pushstring(L, path);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, operation);
    lua_setfield(L, -2, "operation");
    lua_pushfstring(L, "storage.%s failed for %s: %s", operation, path, strerror(error));
    lua_setfield(L, -2, "message");
}

static void storage_push_size(lua_State *L, uint64_t value)
{
    if (value <= LUA_MAXINTEGER) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        char text[24];
        snprintf(text, sizeof(text), "%" PRIu64, value);
        lua_pushstring(L, text);
    }
}

static int lua_module_storage_stat(lua_State *L)
{
    const char *path = storage_path(L, 1, false, false);
    struct stat st;

    if (stat(path, &st) != 0) {
        const int error = errno;
        lua_pushnil(L);
        storage_push_error(L, "stat", path, error);
        return 2;
    }

    lua_module_storage_push_stat_table(L, NULL, &st);
    return 1;
}

static int lua_module_storage_mkdir(lua_State *L)
{
    storage_context_changed(L);
    const char *path = storage_path(L, 1, true, false);

    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        return luaL_error(L, "mkdir failed for %s", path);
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_write_file(lua_State *L)
{
    storage_context_changed(L);
    const char *path = storage_path(L, 1, true, false);
    size_t length;
    const char *content = luaL_checklstring(L, 2, &length);
    const char *mode = luaL_optstring(L, 3, "write");
    luaL_argcheck(L, !strcmp(mode, "write") || !strcmp(mode, "append") || !strcmp(mode, "create"), 3, "mode must be write, append, or create");
    FILE *file = fopen(path, !strcmp(mode, "append") ? "ab" : !strcmp(mode, "create") ? "wx" : "wb");
    if (!file) {
        return luaL_error(L, "cannot open file for writing: %s", path);
    }
    bool ok = fwrite(content, 1, length, file) == length && !ferror(file);
    if (fflush(file) || fsync(fileno(file))) {
        ok = false;
    }
    if (fclose(file)) {
        ok = false;
    }
    if (!ok) {
        return luaL_error(L, "write failed: %s", path);
    }
    claw_lua_runtime_log(L, "storage.write_file", "completed");
    lua_pushboolean(L, true);
    return 1;
}

static int lua_module_storage_read_file(lua_State *L)
{
    const char *path = storage_path(L, 1, false, false);
    size_t offset = storage_option(L, 2, "offset", 0, LONG_MAX);
    size_t limit = storage_option(L, 2, "max_bytes", STORAGE_READ_MAX_BYTES, STORAGE_READ_MAX_BYTES);
    bool ranged = !lua_isnoneornil(L, 2);
    storage_guard_t *guard = storage_guard_new(L);
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    guard->file = fopen(path, "rb");
    if (!guard->file) {
        return luaL_error(L, "cannot open file for reading: %s", path);
    }
    if (fseek(guard->file, 0, SEEK_END)) {
        return luaL_error(L, "seek failed: %s", path);
    }
    long size = ftell(guard->file);
    if (size < 0) {
        return luaL_error(L, "file size unavailable: %s", path);
    }
    size_t length = offset < (size_t)size ? (size_t)size - offset : 0;
    if (!ranged && length > limit) {
        return luaL_error(L, "file exceeds read budget; use offset and max_bytes");
    }
    if (length > limit) {
        length = limit;
    }
    if (fseek(guard->file, (long)offset, SEEK_SET)) {
        return luaL_error(L, "seek failed: %s", path);
    }
    if (claw_lua_buffer_resize(buffer, length + 1) != ESP_OK) {
        return luaL_error(L, "read allocation budget exceeded");
    }
    char *bytes = claw_lua_buffer_data(buffer);
    size_t actual = fread(bytes, 1, length, guard->file);
    bool ok = !ferror(guard->file);
    if (fclose(guard->file)) {
        ok = false;
    }
    guard->file = NULL;
    if (!ok) {
        return luaL_error(L, "file read failed: %s", path);
    }
    claw_lua_runtime_log(L, "storage.read_file", "completed");
    lua_pushlstring(L, bytes, actual);
    claw_lua_buffer_release(buffer);
    return 1;
}

static int lua_module_storage_copy_file(lua_State *L)
{
    storage_context_changed(L);
    const char *source = storage_path(L, 1, false, false);
    const char *destination = storage_path(L, 2, true, false);
    luaL_argcheck(L, strcmp(source, destination) != 0, 2, "source and destination are identical");
    size_t maximum = storage_option(L, 3, "max_bytes", INT32_MAX, INT32_MAX);
    bool overwrite = false;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "overwrite");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
        }
        overwrite = lua_toboolean(L, -1); lua_pop(L, 1);
    }
    struct stat info;
    if (stat(source, &info) || !S_ISREG(info.st_mode)) {
        return luaL_error(L, "copy source is not a regular file");
    }
    if (info.st_size < 0 || (uint64_t)info.st_size > maximum) {
        return luaL_error(L, "copy exceeds max_bytes");
    }
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(buffer, STORAGE_COPY_CHUNK_BYTES) != ESP_OK) {
        return luaL_error(L, "copy allocation budget exceeded");
    }
    FILE *input = fopen(source, "rb");
    if (!input) {
        return luaL_error(L, "cannot open copy source");
    }
    FILE *output = fopen(destination, overwrite ? "wb" : "wx");
    if (!output) {
        fclose(input);
        return luaL_error(L, "cannot create copy destination");
    }
    size_t total = 0;
    bool ok = true;
    while (!feof(input)) {
        if (claw_lua_runtime_stop_requested(L)) {
            ok = false;
            break;
        }
        size_t bytes = fread(claw_lua_buffer_data(buffer), 1, STORAGE_COPY_CHUNK_BYTES, input);
        if (ferror(input) || bytes > maximum - total) {
            ok = false;
            break;
        }
        if (fwrite(claw_lua_buffer_data(buffer), 1, bytes, output) != bytes) {
            ok = false;
            break;
        }
        total += bytes;
    }
    if (fclose(input)) {
        ok = false;
    }
    if (fflush(output) || fsync(fileno(output))) {
        ok = false;
    }
    if (fclose(output)) {
        ok = false;
    }
    claw_lua_buffer_release(buffer);
    if (!ok) {
        unlink(destination);
        return luaL_error(L, "copy incomplete; destination removed");
    }
    lua_pushboolean(L, true);
    return 1;
}

static int lua_module_storage_listdir(lua_State *L)
{
    const char *path = storage_path(L, 1, false, false);
    storage_guard_t *guard = storage_guard_new(L);
    guard->directory = opendir(path);
    if (!guard->directory) {
        return luaL_error(L, "opendir failed: %s", path);
    }
    claw_lua_json_new_array(L);
    int array = lua_gettop(L);
    lua_Integer index = 0;
    struct dirent *entry;
    while ((entry = readdir(guard->directory))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") || storage_text_internal(entry->d_name)) {
            continue;
        }
        const char *full = lua_pushfstring(L, "%s/%s", path, entry->d_name);
        if (!claw_lua_runtime_path_access(L, full, false, false)) {
            lua_pop(L, 1);
            continue;
        }
        if (++index > STORAGE_LIST_MAX_ENTRIES) {
            return luaL_error(L, "directory exceeds entry budget");
        }
        struct stat info;
        if (!stat(full, &info)) {
            lua_module_storage_push_stat_table(L, entry->d_name, &info);
        } else {
            lua_newtable(L);
            lua_pushstring(L, entry->d_name);
            lua_setfield(L, -2, "name");
        }
        lua_rawseti(L, array, index);
        lua_pop(L, 1);
    }
    closedir(guard->directory); guard->directory = NULL;
    return 1;
}

static int lua_module_storage_remove(lua_State *L)
{
    storage_context_changed(L);
    const char *path = storage_path(L, 1, true, true);

    /* ESP-IDF remove() may only unlink; directories require rmdir(). */
    int result = unlink(path);
    if (result != 0 && errno == EISDIR) {
        result = rmdir(path);
    }
    if (result != 0) {
        const int error = errno;
        return luaL_error(L, "remove failed for %s: %s", path, strerror(error));
    }

    lua_pushboolean(L, 1);
    return 1;
}

enum { STORAGE_TREE_PATH_MAX = 1024, STORAGE_TREE_DEPTH_MAX = 16 };

typedef struct {
    char path[STORAGE_TREE_PATH_MAX];
} storage_tree_t;

static int storage_tree_stat(const char *path, struct stat *st)
{
#ifdef ESP_PLATFORM
    /* ESP-IDF FATFS and LittleFS do not support symbolic links. */
    return stat(path, st);
#else
    return lstat(path, st);
#endif
}

static int storage_remove_tree(storage_tree_t *tree, unsigned depth)
{
    if (storage_text_internal(tree->path)) {
        return EBUSY;
    }
    struct stat st;
    if (storage_tree_stat(tree->path, &st) != 0) {
        return errno == ENOENT ? 0 : errno;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(tree->path) == 0 || errno == ENOENT ? 0 : errno;
    }
    if (depth >= STORAGE_TREE_DEPTH_MAX) {
        return ELOOP;
    }

    DIR *dir = opendir(tree->path);
    if (!dir) {
        return errno;
    }
    size_t parent_len = strlen(tree->path);
    int error = 0;
    while (!error) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            error = errno;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        size_t name_len = strlen(entry->d_name);
        if (parent_len + name_len + 2 > sizeof(tree->path)) {
            error = ENAMETOOLONG;
            break;
        }
        tree->path[parent_len] = '/';
        memcpy(tree->path + parent_len + 1, entry->d_name, name_len + 1);
        error = storage_remove_tree(tree, depth + 1);
        /* Retain the failing child's path for diagnostics. */
        if (!error) {
            tree->path[parent_len] = '\0';
        }
    }
    if (closedir(dir) != 0 && !error) {
        error = errno;
    }
    if (!error && rmdir(tree->path) != 0 && errno != ENOENT) {
        error = errno;
    }
    return error;
}

static int lua_module_storage_remove_tree(lua_State *L)
{
    storage_context_changed(L);
    size_t len = 0;
    const char *path = luaL_checklstring(L, 1, &len);
    luaL_argcheck(L, strlen(path) == len, 1, "path contains a NUL byte");
    const char *root = lua_module_storage_base_path();
    size_t root_len = root ? strlen(root) : 0;
    while (root_len > 1 && root[root_len - 1] == '/') {
        root_len--;
    }
    int error = 0;
    /* Only canonical descendants of DATA are eligible for recursive deletion. */
    if (!root_len || root[0] != '/' || len <= root_len + 1 || strncmp(path, root, root_len) || path[root_len] != '/') {
        error = EINVAL;
    }
    for (const char *part = path; !error && *part;) {
        if (*part == '/') {
            part++;
        }
        size_t n = strcspn(part, "/");
        if (!n || (n == 1 && part[0] == '.') || (n == 2 && !strncmp(part, "..", 2))) {
            error = EINVAL;
            break;
        }
        part += n;
        if (*part && !part[1]) {
            error = EINVAL;
        }
    }
    if (!error && len >= STORAGE_TREE_PATH_MAX) {
        error = ENAMETOOLONG;
    }
    if (!error && !claw_lua_runtime_path_access(L, path, true, true)) {
        error = EACCES;
    }
    if (!error && storage_text_internal(path)) {
        error = EBUSY;
    }
    if (error) {
        lua_pushnil(L);
        storage_push_error(L, "remove_tree", path, error);
        return 2;
    }
    const char *recovery = storage_edit_recover(L, path);
    if (recovery) {
        return storage_text_error(L, recovery, "cannot recover target before recursive removal");
    }
    /* Lua owns the buffer even if allocating an error table raises an exception. */
    storage_tree_t *tree = lua_newuserdata(L, sizeof(*tree));
    bool missing_parent = false;
    memcpy(tree->path, path, len + 1);
    /* Reject symlink ancestors before walking; callers must own the tree exclusively. */
    for (size_t i = root_len + 1; i < len; i++) {
        if (tree->path[i] != '/') {
            continue;
        }
        tree->path[i] = '\0';
        struct stat st;
        if (storage_tree_stat(tree->path, &st) != 0) {
            error = errno;
            missing_parent = error == ENOENT;
        } else if (!S_ISDIR(st.st_mode)) {
            error = ENOTDIR;
        }
        if (error) {
            break;
        }
        tree->path[i] = '/';
    }
    if (!error) {
        error = storage_remove_tree(tree, 0);
    }
    if (error && !missing_parent) {
        lua_pushnil(L);
        storage_push_error(L, "remove_tree", tree->path, error);
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_rename(lua_State *L)
{
    storage_context_changed(L);
    const char *old_path = storage_path(L, 1, true, true);
    const char *new_path = storage_path(L, 2, true, true);

    if (rename(old_path, new_path) != 0) {
        return luaL_error(L, "rename failed from %s to %s: %s", old_path, new_path, strerror(errno));
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_get_free_space(lua_State *L)
{
    const char *base_path = lua_module_storage_base_path();
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (!base_path || !base_path[0]) {
        return luaL_error(L, "storage root is not configured");
    }

    /* Use the DATA backend registered by the application. */
    esp_err_t err = claw_paths_get_space(CLAW_PATH_DATA, &total, &free_bytes);

    if (err != ESP_OK) {
        return luaL_error(L, "failed to query storage free space: %s", esp_err_to_name(err));
    }

    lua_newtable(L);
    storage_push_size(L, total);
    lua_setfield(L, -2, "total");
    storage_push_size(L, free_bytes);
    lua_setfield(L, -2, "free");
    storage_push_size(L, (total - free_bytes));
    lua_setfield(L, -2, "used");
    return 1;
}

static const char *lua_module_storage_check_setting_key(lua_State *L)
{
    size_t len = 0;
    const char *key = luaL_checklstring(L, 1, &len);

    luaL_argcheck(L, len > 0 && len <= 15 && strlen(key) == len, 1, "setting key must be 1-15 bytes without NUL");
    return key;
}

static int lua_module_storage_get_app_setting(lua_State *L)
{
    const char *key = lua_module_storage_check_setting_key(L);
    bool has_default = lua_gettop(L) >= 2;
    claw_lua_buffer_handle_t buffer = claw_lua_buffer_new(L);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LUA_STORAGE_NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        if (has_default) {
            lua_pushvalue(L, 2);
        } else {
            lua_pushnil(L);
        }
        return 1;
    }
    if (err != ESP_OK) {
        return luaL_error(L, "nvs_open failed: %s", esp_err_to_name(err));
    }

    size_t size = 0;
    err = nvs_get_str(handle, key, NULL, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        if (has_default) {
            lua_pushvalue(L, 2);
        } else {
            lua_pushnil(L);
        }
        return 1;
    }
    if (err != ESP_OK || size == 0 || size > LUA_STORAGE_SETTING_MAX_SIZE) {
        nvs_close(handle);
        return luaL_error(L, "nvs_get_str(%s) failed: %s", key, err == ESP_OK ? "invalid size" : esp_err_to_name(err));
    }

    if (claw_lua_buffer_resize(buffer, size) != ESP_OK) {
        nvs_close(handle);
        return luaL_error(L, "setting allocation failed");
    }
    char *value = claw_lua_buffer_data(buffer);
    err = nvs_get_str(handle, key, value, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        claw_lua_buffer_release(buffer);
        return luaL_error(L, "nvs_get_str(%s) failed: %s", key, esp_err_to_name(err));
    }
    lua_pushlstring(L, value, size - 1);
    claw_lua_buffer_release(buffer);
    return 1;
}

static int lua_module_storage_set_app_setting(lua_State *L)
{
    const char *key = lua_module_storage_check_setting_key(L);
    size_t len = 0;
    const char *value = luaL_checklstring(L, 2, &len);
    luaL_argcheck(L, len < LUA_STORAGE_SETTING_MAX_SIZE && strlen(value) == len, 2, "setting value must be under 4096 bytes without NUL");

    nvs_handle_t handle;
    esp_err_t err = nvs_open(LUA_STORAGE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return luaL_error(L, "nvs_open failed: %s", esp_err_to_name(err));
    }
    err = nvs_set_str(handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        return luaL_error(L, "nvs_set_str(%s) failed: %s", key, esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

int luaopen_storage(lua_State *L)
{
    lua_newtable(L);
    storage_register_locked(L, "read_lines", storage_read_lines);
    storage_register_locked(L, "edit_file", storage_edit_file);
    storage_register_locked(L, "grep_files", storage_grep_files);
    lua_pushcfunction(L, lua_module_storage_get_root_dir);
    lua_setfield(L, -2, "get_root_dir");
    lua_pushcfunction(L, lua_module_storage_join_path);
    lua_setfield(L, -2, "join_path");
    storage_register_locked(L, "exists", lua_module_storage_exists);
    storage_register_locked(L, "stat", lua_module_storage_stat);
    storage_register_locked(L, "mkdir", lua_module_storage_mkdir);
    storage_register_locked(L, "write_file", lua_module_storage_write_file);
    storage_register_locked(L, "read_file", lua_module_storage_read_file);
    storage_register_locked(L, "copy_file", lua_module_storage_copy_file);
    storage_register_locked(L, "listdir", lua_module_storage_listdir);
    storage_register_locked(L, "remove", lua_module_storage_remove);
    storage_register_locked(L, "remove_tree", lua_module_storage_remove_tree);
    storage_register_locked(L, "rename", lua_module_storage_rename);
    lua_pushcfunction(L, lua_module_storage_get_free_space);
    lua_setfield(L, -2, "get_free_space");
    lua_pushcfunction(L, lua_module_storage_get_app_setting);
    lua_setfield(L, -2, "get_app_setting");
    lua_pushcfunction(L, lua_module_storage_set_app_setting);
    lua_setfield(L, -2, "set_app_setting");
    return 1;
}

esp_err_t lua_module_storage_register(claw_lua_runtime_handle_t runtime)
{
    storage_context_handle_t context = storage_context_create();
    if (!context) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = claw_lua_runtime_register_module(runtime, "storage", luaopen_storage, context, storage_context_delete);
    if (error != ESP_OK) {
        storage_context_delete(context);
    }
    return error;
}

CLAW_LUA_MODULE_DEFINE(lua_module_storage_desc, "storage", lua_module_storage_register);
