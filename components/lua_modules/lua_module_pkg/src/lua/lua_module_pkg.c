/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_pkg.h"

#include <stdint.h>
#include <string.h>

#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "claw_pkg.h"
#include "esp_timer.h"
#include "lauxlib.h"

#define PKG_MODULE_NAME     "pkg"
#define PKG_WATCH_METATABLE "pkg.watch"
#define PKG_ICON_PATH_SIZE  192

typedef struct {
    claw_lua_guard_t guard;
    // Registered listener owner; claw_pkg_delete() refuses while the listener remains, so no lease is held.
    claw_pkg_handle_t pkg;
    claw_lua_event_queue_handle_t queue;
} pkg_watch_t;

static const char *const s_actions[] = {"refresh", "check", "install", "remove", "login", "logout", "publish"};
static const char *const s_states[] = {"queued", "running", "done", "failed", "cancelled"};

static claw_service_ref_handle_t pkg_ref(lua_State *L)
{
    return claw_lua_module_context(L, PKG_MODULE_NAME);
}

static claw_pkg_handle_t pkg_acquire(lua_State *L)
{
    claw_service_ref_handle_t ref = pkg_ref(L);
    return ref ? claw_service_ref_acquire(ref) : NULL;
}

static void pkg_release(lua_State *L)
{
    claw_service_ref_release(pkg_ref(L));
}

static int pkg_unavailable(lua_State *L)
{
    return claw_lua_module_error(L, "unavailable", "package manager is not available");
}

static int pkg_error(lua_State *L, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_ARG:
        return claw_lua_module_error(L, "invalid_argument", "invalid argument");
    case ESP_ERR_NO_MEM:
        return claw_lua_module_error(L, "busy", "too many active jobs or out of memory");
    case ESP_ERR_INVALID_STATE:
        return claw_lua_module_error(L, "busy", "package already has an active job or the service is stopping");
    case ESP_ERR_NOT_FOUND:
        return claw_lua_module_error(L, "not_found", "no such job");
    default:
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
}

static claw_pkg_kind_t check_kind(lua_State *L, int index)
{
    claw_pkg_kind_t kind;
    if (!claw_pkg_kind_from_name(luaL_checkstring(L, index), &kind)) {
        luaL_argerror(L, index, "kind must be \"app\" or \"skill\"");
    }
    return kind;
}

static uint32_t check_job_id(lua_State *L, int index)
{
    lua_Integer id = luaL_checkinteger(L, index);
    luaL_argcheck(L, id > 0 && id <= UINT32_MAX, index, "invalid job id");
    return (uint32_t)id;
}

static const char *opt_field_string(lua_State *L, int table, const char *key)
{
    lua_getfield(L, table, key);
    const char *value = luaL_optstring(L, -1, NULL);
    lua_pop(L, 1); // The table keeps the string alive.
    return value;
}

static void check_query(lua_State *L, int index, claw_pkg_query_t *query)
{
    luaL_checktype(L, index, LUA_TTABLE);
    memset(query, 0, sizeof(*query));
    lua_getfield(L, index, "kind");
    query->kind = check_kind(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, index, "page");
    lua_Integer page = luaL_optinteger(L, -1, 1);
    lua_pop(L, 1);
    luaL_argcheck(L, page > 0 && page <= UINT32_MAX, index, "page must be positive");
    query->page = (uint32_t)page;
    query->q = opt_field_string(L, index, "q");
    query->category = opt_field_string(L, index, "category");
    query->lang = opt_field_string(L, index, "lang");
}

static void push_job(lua_State *L, const claw_pkg_job_info_t *info)
{
    lua_createtable(L, 0, 11);
    lua_pushinteger(L, info->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, s_actions[info->action]);
    lua_setfield(L, -2, "action");
    if (info->action != CLAW_PKG_ACTION_LOGIN && info->action != CLAW_PKG_ACTION_LOGOUT) {
        lua_pushstring(L, claw_pkg_kind_name(info->kind));
        lua_setfield(L, -2, "kind");
    }
    lua_pushstring(L, s_states[info->state]);
    lua_setfield(L, -2, "state");
    if (info->package[0]) {
        lua_pushstring(L, info->package);
        lua_setfield(L, -2, "package");
    }
    if (info->version[0]) {
        lua_pushstring(L, info->version);
        lua_setfield(L, -2, "version");
    }
    if (info->phase) {
        lua_pushstring(L, info->phase);
        lua_setfield(L, -2, "phase");
    }
    if (info->result) {
        lua_pushstring(L, info->result);
        lua_setfield(L, -2, "result");
    }
    lua_pushinteger(L, (lua_Integer)info->done);
    lua_setfield(L, -2, "done");
    lua_pushinteger(L, (lua_Integer)info->total);
    lua_setfield(L, -2, "total");
    if (info->error_code[0]) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, info->error_code);
        lua_setfield(L, -2, "code");
        lua_pushstring(L, info->error_message);
        lua_setfield(L, -2, "message");
        lua_setfield(L, -2, "error");
    }
}

static bool job_finished(const claw_pkg_job_info_t *info)
{
    return info->state != CLAW_PKG_JOB_QUEUED && info->state != CLAW_PKG_JOB_RUNNING;
}

static int push_job_id(lua_State *L, esp_err_t err, uint32_t job)
{
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    lua_pushinteger(L, job);
    return 1;
}

/* --- Requests --- */

static int lua_pkg_refresh(lua_State *L)
{
    claw_pkg_query_t query;
    check_query(L, 1, &query);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_refresh(pkg, &query, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_check(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_check(pkg, kind, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_install(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    const char *id = luaL_checkstring(L, 2);
    luaL_argcheck(L, claw_pkg_id_is_valid(id), 2, "invalid package id");
    bool replace = false;
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        lua_getfield(L, 3, "replace");
        replace = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_install(pkg, kind, id, replace, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_remove(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    const char *id = luaL_checkstring(L, 2);
    luaL_argcheck(L, claw_pkg_id_is_valid(id), 2, "invalid package id");
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_remove(pkg, kind, id, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_publish(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    const char *id = luaL_checkstring(L, 2);
    luaL_argcheck(L, claw_pkg_id_is_valid(id), 2, "invalid package id");
    const char *version = NULL;
    const char *notes = NULL;
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        version = opt_field_string(L, 3, "version");
        notes = opt_field_string(L, 3, "notes");
    }
    luaL_argcheck(L, !notes || strlen(notes) <= CLAW_PKG_NOTES_MAX_LEN, 3, "notes too long");
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_publish(pkg, kind, id, version && version[0] ? version : NULL, notes, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_login(lua_State *L)
{
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_login(pkg, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_logout(lua_State *L)
{
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    uint32_t job = 0;
    esp_err_t err = claw_pkg_logout(pkg, &job);
    pkg_release(L);
    return push_job_id(L, err, job);
}

static int lua_pkg_cancel(lua_State *L)
{
    uint32_t job = check_job_id(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    esp_err_t err = claw_pkg_cancel(pkg, job);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* --- Queries --- */

static int lua_pkg_job(lua_State *L)
{
    uint32_t job = check_job_id(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    claw_pkg_job_info_t info;
    esp_err_t err = claw_pkg_job(pkg, job, &info);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    push_job(L, &info);
    return 1;
}

static int lua_pkg_jobs(lua_State *L)
{
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    claw_pkg_job_info_t jobs[CLAW_PKG_MAX_JOBS];
    size_t count = 0;
    esp_err_t err = claw_pkg_jobs(pkg, jobs, &count);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < count; ++i) {
        push_job(L, &jobs[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static int lua_pkg_catalog(lua_State *L)
{
    claw_pkg_query_t query;
    check_query(L, 1, &query);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    char *json = NULL;
    esp_err_t err = claw_pkg_catalog(pkg, &query, &json);
    pkg_release(L);
    if (err == ESP_ERR_NOT_FOUND) {
        return claw_lua_module_error(L, "not_cached", "refresh this query first");
    }
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int lua_pkg_installed(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    char *json = NULL;
    esp_err_t err = claw_pkg_installed(pkg, kind, &json);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int lua_pkg_packages(lua_State *L)
{
    claw_pkg_kind_t kind = check_kind(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    char *json = NULL;
    esp_err_t err = claw_pkg_local(pkg, kind, &json);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int lua_pkg_account(lua_State *L)
{
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    claw_pkg_account_t account;
    esp_err_t err = claw_pkg_account(pkg, &account);
    pkg_release(L);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, account.signed_in);
    lua_setfield(L, -2, "signed_in");
    const char *const fields[][2] = {
        {"account", account.account}, {"user_code", account.user_code},
        {"verification_uri", account.verification_uri},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (fields[i][1][0]) {
            lua_pushstring(L, fields[i][1]);
            lua_setfield(L, -2, fields[i][0]);
        }
    }
    return 1;
}

static int lua_pkg_icon(lua_State *L)
{
    const char *url = luaL_checkstring(L, 1);
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    char path[PKG_ICON_PATH_SIZE];
    esp_err_t err = claw_pkg_icon(pkg, url, path, sizeof(path));
    pkg_release(L);
    switch (err) {
    case ESP_OK:
        lua_pushstring(L, path);
        return 1;
    case ESP_ERR_NOT_FOUND:
        return claw_lua_module_error(L, "pending", "icon download queued");
    case ESP_ERR_INVALID_STATE:
        return claw_lua_module_error(L, "failed", "icon download failed");
    default:
        return claw_lua_module_error(L, "invalid_argument", "not a store icon URL");
    }
}

/* --- Waiting --- */

static void queue_notify(void *ctx)
{
    const uint8_t changed = 1;
    (void)claw_lua_event_queue_push(ctx, &changed); // A full queue already holds a pending change.
}

static bool drain_queue(claw_lua_event_queue_handle_t queue)
{
    uint8_t item;
    bool changed = false;
    while (claw_lua_event_queue_pop(queue, &item)) {
        changed = true;
    }
    return changed;
}

static esp_err_t open_queue(claw_pkg_handle_t pkg, claw_lua_event_queue_handle_t *out)
{
    const claw_lua_event_queue_config_t config = {
        .capacity = 1,
        .item_size = sizeof(uint8_t),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_NEWEST,
        .kind = PKG_WATCH_METATABLE,
    };
    esp_err_t err = claw_lua_event_queue_create(NULL, &config, out);
    if (err == ESP_OK) {
        err = claw_pkg_add_listener(pkg, queue_notify, *out);
        if (err != ESP_OK) {
            claw_lua_event_queue_delete(*out);
            *out = NULL;
        }
    }
    return err;
}

static void close_queue(claw_pkg_handle_t pkg, claw_lua_event_queue_handle_t queue)
{
    (void)claw_pkg_remove_listener(pkg, queue_notify, queue);
    claw_lua_event_queue_delete(queue);
}

static int lua_pkg_wait(lua_State *L)
{
    uint32_t job = check_job_id(L, 1);
    lua_Integer timeout_ms = luaL_optinteger(L, 2, -1);
    luaL_argcheck(L, timeout_ms >= -1 && timeout_ms <= INT32_MAX, 2, "timeout_ms must be >= 0");
    claw_pkg_handle_t pkg = pkg_acquire(L);
    if (!pkg) {
        return pkg_unavailable(L);
    }
    claw_lua_event_queue_handle_t queue = NULL;
    esp_err_t err = open_queue(pkg, &queue);
    // A zero deadline waits without a call timeout; timeout_ms = 0 polls through an already-passed deadline.
    const int64_t deadline = timeout_ms < 0 ? 0 : esp_timer_get_time() + timeout_ms * 1000;
    claw_lua_wait_result_t waited = CLAW_LUA_WAIT_READY;
    claw_pkg_job_info_t info = {0};
    while (err == ESP_OK) {
        err = claw_pkg_job(pkg, job, &info);
        if (err != ESP_OK || job_finished(&info) || waited != CLAW_LUA_WAIT_READY) {
            break;
        }
        const claw_lua_wait_source_t source = claw_lua_event_queue_source(queue);
        waited = claw_lua_wait_any_until_try(L, &source, 1, deadline, NULL);
        drain_queue(queue);
    }
    if (queue) {
        close_queue(pkg, queue);
    }
    pkg_release(L);
    if (waited == CLAW_LUA_WAIT_STOPPED) {
        claw_lua_runtime_check_interrupt(L);
    }
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    if (!job_finished(&info)) {
        return claw_lua_module_error(L, "timeout", "job is still running");
    }
    push_job(L, &info);
    return 1;
}

static pkg_watch_t *check_watch(lua_State *L)
{
    pkg_watch_t *watch = luaL_checkudata(L, 1, PKG_WATCH_METATABLE);
    if (!watch->pkg) {
        luaL_error(L, "pkg watcher is closed");
    }
    return watch;
}

static void watch_close(pkg_watch_t *watch)
{
    if (!watch->pkg) {
        return;
    }
    close_queue(watch->pkg, watch->queue);
    watch->queue = NULL;
    watch->pkg = NULL;
}

static void watch_guard_release(claw_lua_guard_t *guard)
{
    watch_close((pkg_watch_t *)guard);
}

static int lua_pkg_watch(lua_State *L)
{
    pkg_watch_t *watch = lua_newuserdata(L, sizeof(*watch));
    memset(watch, 0, sizeof(*watch));
    luaL_setmetatable(L, PKG_WATCH_METATABLE);
    claw_service_ref_handle_t ref = pkg_ref(L);
    claw_pkg_handle_t pkg = ref ? claw_service_ref_acquire(ref) : NULL;
    if (!pkg) {
        return pkg_unavailable(L);
    }
    esp_err_t err = open_queue(pkg, &watch->queue);
    claw_service_ref_release(ref);
    if (err != ESP_OK) {
        return pkg_error(L, err);
    }
    watch->pkg = pkg;
    claw_lua_guard_attach(L, &watch->guard, PKG_WATCH_METATABLE, watch_guard_release);
    return 1;
}

static int lua_pkg_watch_take(lua_State *L)
{
    lua_pushboolean(L, drain_queue(check_watch(L)->queue));
    return 1;
}

static int lua_pkg_watch_close(lua_State *L)
{
    pkg_watch_t *watch = luaL_checkudata(L, 1, PKG_WATCH_METATABLE);
    claw_lua_guard_detach(&watch->guard);
    watch_close(watch);
    return 0;
}

static bool watch_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    pkg_watch_t *watch = luaL_testudata(L, index, PKG_WATCH_METATABLE);
    if (!watch || !watch->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(watch->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_watch_adapter = {
    .get_source = watch_get_source,
};

int luaopen_pkg(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"refresh", lua_pkg_refresh}, {"catalog", lua_pkg_catalog}, {"check", lua_pkg_check},
        {"install", lua_pkg_install}, {"remove", lua_pkg_remove}, {"cancel", lua_pkg_cancel},
        {"job", lua_pkg_job}, {"jobs", lua_pkg_jobs}, {"wait", lua_pkg_wait},
        {"installed", lua_pkg_installed}, {"icon", lua_pkg_icon}, {"watch", lua_pkg_watch},
        {"publish", lua_pkg_publish}, {"login", lua_pkg_login}, {"logout", lua_pkg_logout},
        {"packages", lua_pkg_packages}, {"account", lua_pkg_account},
        {NULL, NULL},
    };
    static const luaL_Reg methods[] = {
        {"take", lua_pkg_watch_take}, {"close", lua_pkg_watch_close}, {NULL, NULL},
    };
    if (luaL_newmetatable(L, PKG_WATCH_METATABLE)) {
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_pkg_watch_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, lua_pkg_watch_close);
        lua_setfield(L, -2, "__close");
        claw_lua_wait_register_metatable(L, -1, &s_watch_adapter);
    }
    lua_pop(L, 1);
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_pkg_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t service)
{
    if (!service) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_lua_runtime_register_module(runtime, PKG_MODULE_NAME, luaopen_pkg, service, NULL);
}

static esp_err_t lua_module_pkg_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_pkg_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_pkg_desc = {
    .id = PKG_MODULE_NAME, .install = lua_module_pkg_install,
};
