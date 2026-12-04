/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Stock Lua libraries; only entry points that name files, spawn commands or touch process state are wrapped.
#include "claw_lua_internal.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lauxlib.h"
#include "lualib.h"
#include "sdkconfig.h"
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64 && \
    CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define STDLIB_TASK_CPU_TIME 1
#define STDLIB_US_PER_SECOND 1000000.0
#endif

#define STDLIB_MAX_FILE_BUFFER 4096
#define STDLIB_BINARY_DENIED "binary chunks are not supported"
#define STDLIB_DEBUG_INFO_ALL "Slnrtu"
#define STDLIB_C_LOCALE "C"
#define STDLIB_TMPNAME_TEMPLATE "lua_XXXXXX"
#define STDLIB_COMMAND_FUNCTION "execute"

// Upvalues shared by os.execute and io.popen.
enum {
    STDLIB_UPVALUE_ORIGINAL = 1,
    STDLIB_UPVALUE_REQUIRE,
    STDLIB_UPVALUE_OUTPUT,
    STDLIB_UPVALUE_ERROR,
};

// Calls the original function in upvalue 1 with the current arguments.
static int stdlib_delegate(lua_State *L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// Pushes the standard (fail, message, errno) triple.
static int stdlib_fail(lua_State *L, int error, const char *path)
{
    errno = error;
    return luaL_fileresult(L, 0, path);
}

// Raises the error liolib reports when io.lines/io.input/io.output cannot open a file.
static int stdlib_open_error(lua_State *L, const char *path, int error)
{
    return luaL_error(L, "cannot open file '%s' (%s)", path, strerror(error));
}

// liolib's io_fclose, plus returning the runtime-wide open-file slot.
static int stdlib_fclose(lua_State *L)
{
    luaL_Stream *stream = luaL_checkudata(L, 1, LUA_FILEHANDLE);
    claw_lua_vm_file_untrack(L, stream->f);
    errno = 0;
    int closed = fclose(stream->f) == 0;
    claw_lua_runtime_file_release(claw_lua_runtime_from_state(L));
    return luaL_fileresult(L, closed, NULL);
}

static bool stdlib_file_reserve(lua_State *L)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (claw_lua_runtime_file_reserve(runtime)) {
        return true;
    }
    // Unreachable handles of this VM keep their slots until finalized.
    lua_gc(L, LUA_GCCOLLECT);
    return claw_lua_runtime_file_reserve(runtime);
}

// Calls the original opener in upvalue 1 holding a file slot, which moves to the file at result index
// `file`. Returns the result count, or -1 without touching the stack when no slot is free.
static int stdlib_open_counted(lua_State *L, int file)
{
    if (!stdlib_file_reserve(L)) {
        return -1;
    }
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    if (lua_pcall(L, lua_gettop(L) - 1, LUA_MULTRET, 0) != LUA_OK) {
        claw_lua_runtime_file_release(runtime);
        return lua_error(L);
    }
    luaL_Stream *stream = lua_gettop(L) >= file ? luaL_testudata(L, file, LUA_FILEHANDLE) : NULL;
    if (stream && stream->closef) {
        stream->closef = stdlib_fclose;
        claw_lua_vm_file_track(L, stream->f);
    } else {
        claw_lua_runtime_file_release(runtime);
    }
    return lua_gettop(L);
}

// liolib's l_checkmode: '[rwa]%+?b*'.
static bool stdlib_mode_valid(const char *mode)
{
    return *mode && strchr("rwa", *mode++) && (*mode != '+' || (++mode, true)) && strspn(mode, "b") == strlen(mode);
}

static int stdlib_io_open(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    const char *mode = luaL_optstring(L, 2, "r");
    luaL_argcheck(L, stdlib_mode_valid(mode), 2, "invalid mode");
    if (!claw_lua_runtime_path_access(L, path, mode[0] != 'r' || strchr(mode, '+'), false)) {
        return stdlib_fail(L, EACCES, path);
    }
    int results = stdlib_open_counted(L, 1);
    return results < 0 ? stdlib_fail(L, EMFILE, path) : results;
}

static int stdlib_io_lines(lua_State *L)
{
    if (lua_isnoneornil(L, 1)) {
        return stdlib_delegate(L);
    }
    const char *path = luaL_checkstring(L, 1);
    if (!claw_lua_runtime_path_access(L, path, false, false)) {
        return stdlib_open_error(L, path, EACCES);
    }
    int results = stdlib_open_counted(L, 4);
    return results < 0 ? stdlib_open_error(L, path, EMFILE) : results;
}

static int stdlib_io_file(lua_State *L, bool write)
{
    const char *path = lua_isnoneornil(L, 1) ? NULL : lua_tostring(L, 1);
    if (!path) {
        return stdlib_delegate(L);
    }
    if (!claw_lua_runtime_path_access(L, path, write, false)) {
        return stdlib_open_error(L, path, EACCES);
    }
    int results = stdlib_open_counted(L, 1);
    return results < 0 ? stdlib_open_error(L, path, EMFILE) : results;
}

static int stdlib_io_input(lua_State *L)
{
    return stdlib_io_file(L, false);
}

static int stdlib_io_output(lua_State *L)
{
    return stdlib_io_file(L, true);
}

// The C library places temporary files outside the writable DATA root.
static int stdlib_io_tmpfile(lua_State *L)
{
    return stdlib_fail(L, EACCES, NULL);
}

// Stdio buffers live outside the VM budget, so a requested size is only a hint up to a fixed cap.
static int stdlib_file_setvbuf(lua_State *L)
{
    lua_Integer size = luaL_optinteger(L, 3, LUAL_BUFFERSIZE);
    if (size < 0) {
        // Stock setvbuf would turn this into a huge size_t request that can only fail.
        return stdlib_fail(L, EINVAL, NULL);
    }
    if (size > STDLIB_MAX_FILE_BUFFER) {
        lua_pushinteger(L, STDLIB_MAX_FILE_BUFFER);
        lua_replace(L, 3);
    }
    return stdlib_delegate(L);
}

static int stdlib_os_remove(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    if (!claw_lua_runtime_path_access(L, path, true, true)) {
        return stdlib_fail(L, EACCES, path);
    }
    return stdlib_delegate(L);
}

static int stdlib_os_rename(lua_State *L)
{
    const char *from = luaL_checkstring(L, 1), *to = luaL_checkstring(L, 2);
    if (!claw_lua_runtime_path_access(L, from, true, true) || !claw_lua_runtime_path_access(L, to, true, true)) {
        return stdlib_fail(L, EACCES, NULL);
    }
    return stdlib_delegate(L);
}

// Like POSIX Lua: mkstemp creates the file so the name stays unique, here under the runtime's temp root.
static int stdlib_os_tmpname(lua_State *L)
{
    const char *root = claw_lua_runtime_temp_root(L);
    char path[CLAW_LUA_JOB_PATH_SIZE];
    int written = root ? snprintf(path, sizeof(path), "%s/" STDLIB_TMPNAME_TEMPLATE, root) : -1;
    int fd = written > 0 && (size_t)written < sizeof(path) ? mkstemp(path) : -1;
    if (fd == -1) {
        return luaL_error(L, "unable to generate a unique filename");
    }
    close(fd);
    lua_pushstring(L, path);
    return 1;
}

#ifdef STDLIB_TASK_CPU_TIME
// Processor time of the program: the run-time counter of the task running the VM, in esp_timer microseconds.
static int stdlib_os_clock(lua_State *L)
{
    TaskStatus_t status;
    // The counter only advances when the task is switched out, so close the running slice first.
    taskYIELD();
    vTaskGetInfo(NULL, &status, pdFALSE, eRunning);
    lua_pushnumber(L, (lua_Number)((double)status.ulRunTimeCounter / STDLIB_US_PER_SECOND));
    return 1;
}
#endif

// Calls require(module).execute(command) with (require, module, command) and checks its results.
static int stdlib_command_call(lua_State *L)
{
    const char *module = lua_tostring(L, 2);
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_call(L, 1, 1);
    lua_getfield(L, -1, STDLIB_COMMAND_FUNCTION);
    lua_pushvalue(L, 3);
    lua_call(L, 1, 3);
    if (lua_type(L, -3) != LUA_TSTRING || lua_type(L, -2) != LUA_TSTRING || !lua_isinteger(L, -1)) {
        return luaL_error(L, "%s." STDLIB_COMMAND_FUNCTION " must return stdout, stderr and an integer status", module);
    }
    return 3;
}

// Pushes stdlib_command_call and its 3 arguments; `command` is an absolute index.
static void stdlib_command_push(lua_State *L, const char *module, int command)
{
    lua_pushcfunction(L, stdlib_command_call);
    lua_pushvalue(L, lua_upvalueindex(STDLIB_UPVALUE_REQUIRE));
    lua_pushstring(L, module);
    lua_pushvalue(L, command);
}

// Child output goes straight to the job's own streams, as with an inherited descriptor.
static void stdlib_command_write(lua_State *L, int upvalue, int text)
{
    FILE *file = lua_touserdata(L, lua_upvalueindex(upvalue));
    size_t length = 0;
    const char *data = lua_tolstring(L, text, &length);
    fwrite(data, 1, length, file);
    fflush(file);
}

// os.execute's (true|fail, "exit", status); the status is already an exit code, not a wait status.
static int stdlib_exit_result(lua_State *L, lua_Integer status)
{
    if (status == 0) {
        lua_pushboolean(L, 1);
    } else {
        luaL_pushfail(L);
    }
    lua_pushliteral(L, "exit");
    lua_pushinteger(L, status);
    return 3;
}

// Without a command module this matches system() reporting no processor and a command that cannot start.
static int stdlib_os_execute(lua_State *L)
{
    const char *module = claw_lua_runtime_command_module(L);
    if (!luaL_optstring(L, 1, NULL)) {
        lua_pushboolean(L, module != NULL);
        return 1;
    }
    if (!module) {
        errno = ENOSYS;
        return luaL_execresult(L, -1);
    }
    lua_settop(L, 1);
    stdlib_command_push(L, module, 1);
    lua_call(L, 3, 3);
    stdlib_command_write(L, STDLIB_UPVALUE_OUTPUT, -3);
    stdlib_command_write(L, STDLIB_UPVALUE_ERROR, -2);
    return stdlib_exit_result(L, lua_tointeger(L, -1));
}

// liolib treats the userdata as a luaL_Stream, so the stream must stay the first member.
typedef struct {
    luaL_Stream stream;
    const char *data;
    size_t length;
    size_t offset;
    lua_Integer status;
} stdlib_pipe_t;

static ssize_t stdlib_pipe_read(void *cookie, char *buffer, size_t size)
{
    stdlib_pipe_t *pipe = cookie;
    size_t count = pipe->length - pipe->offset;
    count = count < size ? count : size;
    memcpy(buffer, pipe->data + pipe->offset, count);
    pipe->offset += count;
    return (ssize_t)count;
}

static int stdlib_pipe_close(lua_State *L)
{
    stdlib_pipe_t *pipe = luaL_checkudata(L, 1, LUA_FILEHANDLE);
    claw_lua_vm_file_untrack(L, pipe->stream.f);
    fclose(pipe->stream.f);
    pipe->stream.f = NULL;
    claw_lua_runtime_file_release(claw_lua_runtime_from_state(L));
    return stdlib_exit_result(L, pipe->status);
}

static const cookie_io_functions_t s_stdlib_pipe_io = {.read = stdlib_pipe_read};

// The command runs to completion first; the returned file reads its captured stdout.
static int stdlib_io_popen(lua_State *L)
{
    const char *module = claw_lua_runtime_command_module(L);
    if (!module) {
        return stdlib_delegate(L);
    }
    const char *command = luaL_checkstring(L, 1);
    const char *mode = luaL_optstring(L, 2, "r");
    luaL_argcheck(L, (mode[0] == 'r' || mode[0] == 'w') && !mode[1], 2, "invalid mode");
    if (mode[0] != 'r') {
        return stdlib_fail(L, ENOTSUP, command);
    }
    lua_settop(L, 1);
    // Closed until the stream exists, so a raised error leaves nothing for the finalizer to release.
    stdlib_pipe_t *pipe = lua_newuserdatauv(L, sizeof(*pipe), 1);
    memset(pipe, 0, sizeof(*pipe));
    luaL_setmetatable(L, LUA_FILEHANDLE);
    // Everything that can raise before the protected call happens before the slot is taken.
    stdlib_command_push(L, module, 1);
    if (!stdlib_file_reserve(L)) {
        return stdlib_fail(L, EMFILE, command);
    }
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    if (lua_pcall(L, 3, 3, 0) != LUA_OK) {
        claw_lua_runtime_file_release(runtime);
        return lua_error(L);
    }
    stdlib_command_write(L, STDLIB_UPVALUE_ERROR, -2);
    pipe->data = lua_tolstring(L, -3, &pipe->length);
    pipe->status = lua_tointeger(L, -1);
    lua_pushvalue(L, -3);
    lua_setiuservalue(L, 2, 1);
    pipe->stream.f = fopencookie(pipe, "r", s_stdlib_pipe_io);
    if (!pipe->stream.f) {
        int error = errno;
        claw_lua_runtime_file_release(runtime);
        return stdlib_fail(L, error, command);
    }
    pipe->stream.closef = stdlib_pipe_close;
    claw_lua_vm_file_track(L, pipe->stream.f);
    lua_settop(L, 2);
    return 1;
}

// Only the C locale is available; changing the process-wide locale would affect every task.
static int stdlib_os_setlocale(lua_State *L)
{
    static const char *const categories[] = {"all", "collate", "ctype", "monetary", "numeric", "time", NULL};
    const char *locale = luaL_optstring(L, 1, NULL);
    luaL_checkoption(L, 2, "all", categories);
    if (locale && strcmp(locale, STDLIB_C_LOCALE) && locale[0]) {
        luaL_pushfail(L);
        return 1;
    }
    if (locale) {
        lua_pushliteral(L, STDLIB_C_LOCALE);
        lua_replace(L, 1);
    }
    return stdlib_delegate(L);
}

// The job is the program: os.exit ends it, and its VM is always closed.
static int stdlib_os_exit(lua_State *L)
{
    int status = EXIT_SUCCESS;
    if (lua_isboolean(L, 1)) {
        status = lua_toboolean(L, 1) ? EXIT_SUCCESS : EXIT_FAILURE;
    } else {
        status = (int)luaL_optinteger(L, 1, EXIT_SUCCESS);
    }
    return claw_lua_vm_exit(L, status);
}

// "t" when the load mode admits text chunks; NULL when only binary chunks were requested.
static const char *stdlib_text_mode(lua_State *L, int index)
{
    return strchr(luaL_optstring(L, index, "bt"), 't') ? "t" : NULL;
}

static int stdlib_binary_denied(lua_State *L)
{
    luaL_pushfail(L);
    lua_pushliteral(L, STDLIB_BINARY_DENIED);
    return 2;
}

static int stdlib_load(lua_State *L)
{
    const char *mode = stdlib_text_mode(L, 3);
    if (!mode) {
        return stdlib_binary_denied(L);
    }
    if (lua_gettop(L) < 3) {
        lua_settop(L, 3);
    }
    lua_pushstring(L, mode);
    lua_replace(L, 3);
    return stdlib_delegate(L);
}

static int stdlib_load_file(lua_State *L, const char *path, const char *mode)
{
    if (!path) {
        // The job's standard input is always at end of file.
        return luaL_loadbufferx(L, "", 0, "=stdin", mode);
    }
    if (!claw_lua_runtime_path_access(L, path, false, false)) {
        lua_pushfstring(L, "cannot open %s: %s", path, strerror(EACCES));
        return LUA_ERRFILE;
    }
    return luaL_loadfilex(L, path, mode);
}

static int stdlib_loadfile(lua_State *L)
{
    const char *path = luaL_optstring(L, 1, NULL);
    const char *mode = stdlib_text_mode(L, 2);
    if (!mode) {
        return stdlib_binary_denied(L);
    }
    bool env = !lua_isnone(L, 3);
    if (stdlib_load_file(L, path, mode) != LUA_OK) {
        luaL_pushfail(L);
        lua_insert(L, -2);
        return 2;
    }
    if (env) {
        lua_pushvalue(L, 3);
        if (!lua_setupvalue(L, -2, 1)) {
            lua_pop(L, 1);
        }
    }
    return 1;
}

static int stdlib_dofile_done(lua_State *L, int status, lua_KContext context)
{
    (void)status; (void)context;
    return lua_gettop(L) - 1;
}

static int stdlib_dofile(lua_State *L)
{
    const char *path = luaL_optstring(L, 1, NULL);
    lua_settop(L, 1);
    if (stdlib_load_file(L, path, "t") != LUA_OK) {
        return lua_error(L);
    }
    lua_callk(L, 0, LUA_MULTRET, 0, stdlib_dofile_done);
    return stdlib_dofile_done(L, LUA_OK, 0);
}

// debug.getinfo without option 'f': a stack level can hold a runtime-internal C entry point.
static int stdlib_debug_getinfo(lua_State *L)
{
    int what = lua_type(L, 1) == LUA_TTHREAD ? 3 : 2, level = what - 1;
    if (lua_type(L, level) == LUA_TNUMBER && (what == 2 || lua_tothread(L, 1) == L)) {
        // Skip this wrapper's own frame so levels match the standard function.
        lua_Integer index = luaL_checkinteger(L, level);
        if (index >= 0) {
            luaL_argcheck(L, index < LUA_MAXINTEGER, level, "level out of range");
            lua_pushinteger(L, index + 1);
            lua_replace(L, level);
        }
    }
    if (lua_isnoneornil(L, what)) {
        lua_settop(L, what - 1);
        lua_pushliteral(L, STDLIB_DEBUG_INFO_ALL);
    } else {
        luaL_argcheck(L, !strchr(luaL_checkstring(L, what), 'f'), what, "option 'f' is not available");
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

static bool stdlib_readable(lua_State *L, const char *path)
{
    if (!claw_lua_runtime_path_access(L, path, false, false)) {
        return false;
    }
    FILE *file = fopen(path, "r");
    if (!file) {
        return false;
    }
    fclose(file);
    return true;
}

// loadlib's searchpath with the runtime read policy applied to every candidate.
static const char *stdlib_find(lua_State *L, const char *name, const char *path, const char *sep, const char *dirsep)
{
    if (*sep && strchr(name, *sep)) {
        name = luaL_gsub(L, name, sep, dirsep);
    }
    const char *list = luaL_gsub(L, path, LUA_PATH_MARK, name);
    for (const char *start = list;;) {
        size_t length = strcspn(start, LUA_PATH_SEP);
        const char *candidate = lua_pushlstring(L, start, length);
        if (length && stdlib_readable(L, candidate)) {
            return candidate;
        }
        lua_pop(L, 1);
        if (!start[length]) {
            break;
        }
        start += length + 1;
    }
    lua_pushliteral(L, "no file '");
    luaL_gsub(L, list, LUA_PATH_SEP, "'\n\tno file '");
    lua_pushliteral(L, "'");
    lua_concat(L, 3);
    return NULL;
}

static int stdlib_searchpath(lua_State *L)
{
    if (stdlib_find(L, luaL_checkstring(L, 1), luaL_checkstring(L, 2), luaL_optstring(L, 3, "."),
                    luaL_optstring(L, 4, LUA_DIRSEP))) {
        return 1;
    }
    luaL_pushfail(L);
    lua_insert(L, -2);
    return 2;
}

// loadlib's searcher_Lua over package.path (upvalue 1 is the package table), loading text chunks only.
static int stdlib_searcher(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    lua_getfield(L, lua_upvalueindex(1), "path");
    const char *path = lua_tostring(L, -1);
    if (!path) {
        return luaL_error(L, "'package.path' must be a string");
    }
    const char *file = stdlib_find(L, name, path, ".", LUA_DIRSEP);
    if (!file) {
        return 1;
    }
    if (luaL_loadfilex(L, file, "t") != LUA_OK) {
        return luaL_error(L, "error loading module '%s' from file '%s':\n\t%s", name, file, lua_tostring(L, -1));
    }
    lua_pushstring(L, file);
    return 2;
}

// Replaces t[name] of the table on top with `function`, keeping the original as its upvalue.
static void stdlib_wrap(lua_State *L, const char *name, lua_CFunction function)
{
    lua_getfield(L, -1, name);
    lua_pushcclosure(L, function, 1);
    lua_setfield(L, -2, name);
}

static void stdlib_set(lua_State *L, const char *name, lua_CFunction function)
{
    lua_pushcfunction(L, function);
    lua_setfield(L, -2, name);
}

// Like stdlib_wrap, adding the original require and the job's output and error streams as upvalues.
static void stdlib_wrap_command(lua_State *L, const char *name, lua_CFunction function, FILE *output, FILE *error)
{
    lua_getfield(L, -1, name);
    lua_getglobal(L, "require");
    lua_pushlightuserdata(L, output);
    lua_pushlightuserdata(L, error);
    lua_pushcclosure(L, function, STDLIB_UPVALUE_ERROR);
    lua_setfield(L, -2, name);
}

static void stdlib_stream(lua_State *L, const char *name, FILE *file)
{
    lua_getfield(L, -1, name);
    ((luaL_Stream *)luaL_checkudata(L, -1, LUA_FILEHANDLE))->f = file;
    lua_pop(L, 1);
}

// The debug subset also backs require("debug"): hooks, locals, upvalues and the registry would
// bypass the stop hook and module isolation.
static void stdlib_open_debug(lua_State *L)
{
    lua_newtable(L);
    luaopen_debug(L);
    lua_getfield(L, -1, "traceback");
    lua_setfield(L, -3, "traceback");
    lua_getfield(L, -1, "getinfo");
    lua_pushcclosure(L, stdlib_debug_getinfo, 1);
    lua_setfield(L, -3, "getinfo");
    lua_pop(L, 1);
    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_DBLIBNAME);
    lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_insert(L, -2);
    lua_setfield(L, -2, LUA_DBLIBNAME);
    lua_pop(L, 1);
}

void claw_lua_stdlib_open(lua_State *L, FILE *input, FILE *output, FILE *error)
{
    static const luaL_Reg libraries[] = {
        {LUA_GNAME, luaopen_base}, {LUA_LOADLIBNAME, luaopen_package}, {LUA_COLIBNAME, luaopen_coroutine},
        {LUA_TABLIBNAME, luaopen_table}, {LUA_IOLIBNAME, luaopen_io}, {LUA_OSLIBNAME, luaopen_os},
        {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8},
        {NULL, NULL},
    };
    for (const luaL_Reg *library = libraries; library->name; ++library) {
        luaL_requiref(L, library->name, library->func, 1);
        lua_pop(L, 1);
    }
    lua_pushglobaltable(L);
    stdlib_wrap(L, "load", stdlib_load);
    stdlib_set(L, "loadfile", stdlib_loadfile);
    stdlib_set(L, "dofile", stdlib_dofile);
    lua_pop(L, 1);

    lua_getglobal(L, LUA_IOLIBNAME);
    stdlib_wrap(L, "open", stdlib_io_open);
    stdlib_wrap(L, "lines", stdlib_io_lines);
    stdlib_wrap(L, "input", stdlib_io_input);
    stdlib_wrap(L, "output", stdlib_io_output);
    stdlib_set(L, "tmpfile", stdlib_io_tmpfile);
    stdlib_wrap_command(L, "popen", stdlib_io_popen, output, error);
    // The default input/output registry entries reference these same handles.
    stdlib_stream(L, "stdin", input);
    stdlib_stream(L, "stdout", output);
    stdlib_stream(L, "stderr", error);
    lua_pop(L, 1);
    luaL_getmetatable(L, LUA_FILEHANDLE);
    lua_getfield(L, -1, "__index");
    stdlib_wrap(L, "setvbuf", stdlib_file_setvbuf);
    lua_pop(L, 2);

    lua_getglobal(L, LUA_OSLIBNAME);
    stdlib_wrap(L, "remove", stdlib_os_remove);
    stdlib_wrap(L, "rename", stdlib_os_rename);
    stdlib_wrap(L, "setlocale", stdlib_os_setlocale);
    stdlib_set(L, "tmpname", stdlib_os_tmpname);
#ifdef STDLIB_TASK_CPU_TIME
    stdlib_set(L, "clock", stdlib_os_clock);
#endif
    stdlib_wrap_command(L, "execute", stdlib_os_execute, output, error);
    stdlib_set(L, "exit", stdlib_os_exit);
    lua_pop(L, 1);

    // No dynamic libraries: the C searchers could only probe files outside the path policy.
    lua_getglobal(L, LUA_LOADLIBNAME);
    lua_pushliteral(L, "");
    lua_setfield(L, -2, "cpath");
    stdlib_set(L, "searchpath", stdlib_searchpath);
    lua_getfield(L, -1, "searchers");
    lua_pushvalue(L, -2);
    lua_pushcclosure(L, stdlib_searcher, 1);
    lua_rawseti(L, -2, 2);
    lua_pushnil(L);
    lua_rawseti(L, -2, 4);
    lua_pushnil(L);
    lua_rawseti(L, -2, 3);
    lua_pop(L, 2);

    stdlib_open_debug(L);
}
