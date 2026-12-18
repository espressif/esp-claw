/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_core.h"

char *audio_uri_from_path(const char *path)
{
    if (!path || !*path) {
        return NULL;
    }
    if (strstr(path, "://")) {
        return strdup(path);
    }
    if (*path != '/') {
        return NULL;
    }
    const size_t prefix = sizeof("file://") - 1;
    size_t bytes = strlen(path);
    if (bytes > SIZE_MAX - prefix - 1) {
        return NULL;
    }
    char *uri = malloc(prefix + bytes + 1);
    if (uri) {
        memcpy(uri, "file://", prefix);
        memcpy(uri + prefix, path, bytes + 1);
    }
    return uri;
}

const char *audio_check_source(lua_State *L, int index)
{
    size_t bytes;
    const char *source = luaL_checklstring(L, index, &bytes);
    luaL_argcheck(L, bytes && strlen(source) == bytes, index, "empty source or embedded NUL");
    if (!strncmp(source, "http://", 7) || !strncmp(source, "https://", 8)) {
        const char *host = strstr(source, "://") + 3;
        luaL_argcheck(L, *host && *host != '/', index, "missing source host");
        return source;
    }
    return audio_check_file_path(L, index, false);
}

const char *audio_check_file_path(lua_State *L, int index, bool write)
{
    size_t bytes;
    const char *source = luaL_checklstring(L, index, &bytes);
    luaL_argcheck(L, bytes && strlen(source) == bytes, index, "empty path or embedded NUL");
    const char *path = !strncmp(source, "file://", 7) ? source + 7 : source;
    luaL_argcheck(L, *path == '/' && !strstr(path, "://"), index, "expected an absolute path or file URI");
    luaL_argcheck(L, claw_lua_runtime_path_access(L, path, write, false), index, "path is outside the permitted storage scope");
    return path;
}
