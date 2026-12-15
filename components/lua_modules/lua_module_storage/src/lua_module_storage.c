/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_storage.h"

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
#include "claw_lua_value.h"
#include <inttypes.h>

#define STORAGE_MODULE_NAME "storage"
#define STORAGE_FORMAT_RESTART_DELAY_MS 500
#define STORAGE_FORMAT_DATA_API "storage.format_data"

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

#define STORAGE_LIST_MAX_ENTRIES 1024
#define STORAGE_DIR_GUARD_MT "storage.directory"

static int storage_dir_guard_close(lua_State *L)
{
    DIR **directory = lua_touserdata(L, 1);
    if (*directory) {
        closedir(*directory);
        *directory = NULL;
    }
    return 0;
}

/* Closes the directory even when building the listing raises a Lua error. */
static DIR **storage_dir_guard_new(lua_State *L)
{
    if (luaL_newmetatable(L, STORAGE_DIR_GUARD_MT)) {
        lua_pushcfunction(L, storage_dir_guard_close); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, storage_dir_guard_close); lua_setfield(L, -2, "__close");
    }
    DIR **directory = lua_newuserdatauv(L, sizeof(*directory), 0);
    *directory = NULL;
    lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_remove(L, -2);
    lua_toclose(L, -1);
    return directory;
}

static const char *storage_path(lua_State *L, int index, bool write, bool recursive)
{
    size_t length = 0;
    const char *path = luaL_checklstring(L, index, &length);
    luaL_argcheck(L, strlen(path) == length, index, "path contains a NUL byte");
    luaL_argcheck(L, claw_lua_runtime_path_access(L, path, write, recursive), index,
                  "path is outside the permitted storage scope");
    return path;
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

static int storage_mkdir_error(lua_State *L, const char *path, int error)
{
    return luaL_error(L, "storage.mkdir failed for %s: %s", path, strerror(error));
}

/* Behaves like `mkdir -p`; every created ancestor must also pass the write policy. */
static int lua_module_storage_mkdir(lua_State *L)
{
    const char *target = storage_path(L, 1, true, false);
    const size_t length = strlen(target);
    char *path = lua_newuserdatauv(L, length + 1, 0);
    memcpy(path, target, length + 1);

    // Trim trailing components until mkdir reaches an existing ancestor.
    while (mkdir(path, 0755) != 0) {
        const int error = errno;
        if (error == EEXIST) {
            break;
        }
        char *slash = strrchr(path, '/');
        if (error != ENOENT || !slash || slash == path) {
            return storage_mkdir_error(L, path, error);
        }
        *slash = '\0';
    }
    // FATFS reports ENOENT rather than ENOTDIR below a file, so check the existing level explicitly.
    struct stat st;
    if (stat(path, &st) != 0) {
        return storage_mkdir_error(L, path, errno);
    }
    if (!S_ISDIR(st.st_mode)) {
        return storage_mkdir_error(L, path, ENOTDIR);
    }
    // Restore the trimmed separators one level at a time, creating each directory.
    for (size_t end = strlen(path); end < length; end = strlen(path)) {
        path[end] = '/';
        if (!claw_lua_runtime_path_access(L, path, true, false)) {
            return storage_mkdir_error(L, path, EACCES);
        }
        if (mkdir(path, 0755) != 0 && errno != EEXIST) {
            return storage_mkdir_error(L, path, errno);
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_listdir(lua_State *L)
{
    const char *path = storage_path(L, 1, false, false);
    DIR **directory = storage_dir_guard_new(L);
    *directory = opendir(path);
    if (!*directory) {
        return luaL_error(L, "opendir failed: %s", path);
    }
    claw_lua_json_new_array(L);
    int array = lua_gettop(L);
    lua_Integer index = 0;
    struct dirent *entry;
    while ((entry = readdir(*directory))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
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
    closedir(*directory); *directory = NULL;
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
    if (error) {
        lua_pushnil(L);
        storage_push_error(L, "remove_tree", path, error);
        return 2;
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

static int lua_module_storage_format_data(lua_State *L)
{
    const lua_module_storage_config_t *config = claw_lua_module_context(L, STORAGE_MODULE_NAME);
    lua_createtable(L, 0, 2);
    lua_pushstring(L, lua_module_storage_base_path()); lua_setfield(L, -2, "data_root");
    lua_pushboolean(L, true); lua_setfield(L, -2, "restart");
    int denied = claw_lua_runtime_require_approval(L, STORAGE_FORMAT_DATA_API);
    if (denied) {
        return denied;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    // The format is persisted only together with a restart that cannot be cancelled, so it never outlives the request.
    esp_err_t err = claw_restart_request_committed(config->restart, STORAGE_FORMAT_RESTART_DELAY_MS, "format DATA storage",
                                                   config->commit_format, config->format_ctx);
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "a restart is already pending");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "format_failed", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

int luaopen_storage(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"get_root_dir", lua_module_storage_get_root_dir},
        {"join_path", lua_module_storage_join_path},
        {"exists", lua_module_storage_exists},
        {"stat", lua_module_storage_stat},
        {"mkdir", lua_module_storage_mkdir},
        {"listdir", lua_module_storage_listdir},
        {"remove_tree", lua_module_storage_remove_tree},
        {"get_free_space", lua_module_storage_get_free_space},
        {NULL, NULL},
    };
    luaL_newlib(L, functions);
    const lua_module_storage_config_t *config = claw_lua_module_context(L, STORAGE_MODULE_NAME);
    if (config && config->restart && config->commit_format) {
        lua_pushcfunction(L, lua_module_storage_format_data);
        lua_setfield(L, -2, "format_data");
    }
    return 1;
}

esp_err_t lua_module_storage_register(claw_lua_runtime_handle_t runtime, const lua_module_storage_config_t *config)
{
    lua_module_storage_config_t *context = NULL;
    if (config) {
        context = malloc(sizeof(*context));
        if (!context) {
            return ESP_ERR_NO_MEM;
        }
        *context = *config;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, STORAGE_MODULE_NAME, luaopen_storage, context, free);
    if (err != ESP_OK) {
        free(context);
    }
    return err;
}

static esp_err_t lua_module_storage_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_storage_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_storage_desc = {
    .id = STORAGE_MODULE_NAME, .install = lua_module_storage_install,
};
