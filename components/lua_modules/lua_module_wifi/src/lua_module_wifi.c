/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lauxlib.h"

#define WIFI_MODULE_NAME                "wifi"
#define WIFI_SSID_MAX_LEN               32
#define WIFI_PASSWORD_MIN_LEN           8
#define WIFI_PASSWORD_MAX_LEN           63
#define WIFI_SCAN_RECORDS_MAX           32
#define WIFI_SCAN_LIMIT_DEFAULT         20
#define WIFI_CONNECT_TIMEOUT_DEFAULT_MS 45000
#define WIFI_CONNECT_TIMEOUT_MIN_MS     1000
#define WIFI_CONNECT_TIMEOUT_MAX_MS     120000
#define WIFI_POLL_MS                    100
#define WIFI_MAC_TEXT_SIZE              18
#define WIFI_WATCH_METATABLE            "wifi.watch"
#define WIFI_WATCH_QUEUE_CAPACITY       8

typedef enum {
    WIFI_WAIT_CONTINUE,
    WIFI_WAIT_CANCELLED,
    WIFI_WAIT_EXPIRED,
} wifi_wait_t;

// Copy of the registration config shared by all VMs of one runtime; immutable after registration.
static const lua_module_wifi_config_t *wifi_context(lua_State *L)
{
    const lua_module_wifi_config_t *context = claw_lua_module_context(L, WIFI_MODULE_NAME);
    if (!context) {
        luaL_error(L, "wifi module is not configured");
    }
    return context;
}

static void wifi_set_text(lua_State *L, const char *field, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, field);
}

static void wifi_set_integer(lua_State *L, const char *field, lua_Integer value)
{
    lua_pushinteger(L, value);
    lua_setfield(L, -2, field);
}

static void wifi_set_bool(lua_State *L, const char *field, bool value)
{
    lua_pushboolean(L, value);
    lua_setfield(L, -2, field);
}

static uint32_t wifi_opt_uint(lua_State *L, int options, const char *name, uint32_t def, uint32_t min, uint32_t max)
{
    if (lua_isnoneornil(L, options)) {
        return def;
    }
    luaL_checktype(L, options, LUA_TTABLE);
    if (lua_getfield(L, options, name) == LUA_TNIL) {
        lua_pop(L, 1);
        return def;
    }
    int valid = 0;
    lua_Integer value = lua_tointegerx(L, -1, &valid);
    if (!valid || value < (lua_Integer)min || value > (lua_Integer)max) {
        luaL_argerror(L, options, lua_pushfstring(L, "%s must be an integer in %d..%d", name, (int)min, (int)max));
    }
    lua_pop(L, 1);
    return (uint32_t)value;
}

// Station link details come from the driver; the manager owns the connection state.
static void wifi_push_sta(lua_State *L, const wifi_manager_status_t *status)
{
    lua_createtable(L, 0, 10);
    wifi_set_bool(L, "configured", status->sta_configured);
    wifi_set_bool(L, "connected", status->sta_connected);
    if (status->sta_ssid[0]) {
        wifi_set_text(L, "ssid", status->sta_ssid);
    }
    wifi_ap_record_t ap = {0};
    if (status->sta_connected) {
        wifi_set_text(L, "ip", status->sta_ip);
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            char bssid[WIFI_MAC_TEXT_SIZE];
            snprintf(bssid, sizeof(bssid), MACSTR, MAC2STR(ap.bssid));
            wifi_set_text(L, "bssid", bssid);
            wifi_set_integer(L, "rssi", ap.rssi);
            wifi_set_integer(L, "channel", ap.primary);
            wifi_set_text(L, "auth_mode", wifi_manager_auth_mode_name(ap.authmode));
        }
    } else if (status->sta_configured && status->last_disconnect_reason) {
        esp_err_t err = wifi_manager_reason_to_error(status->last_disconnect_reason);
        wifi_set_text(L, "last_error", err == ESP_ERR_WIFI_PASSWORD ? "auth_failed" :
                      err == ESP_ERR_WIFI_SSID ? "not_found" : "disconnected");
        wifi_set_integer(L, "last_reason", status->last_disconnect_reason);
    }
    lua_setfield(L, -2, "sta");
}

static void wifi_push_ap(lua_State *L, const wifi_manager_status_t *status)
{
    lua_createtable(L, 0, 4);
    wifi_set_bool(L, "active", status->ap_active);
    if (status->ap_ssid[0]) {
        wifi_set_text(L, "ssid", status->ap_ssid);
    }
    if (status->ap_active) {
        wifi_set_text(L, "ip", status->ap_ip);
        wifi_sta_list_t clients = {0};
        if (esp_wifi_ap_get_sta_list(&clients) == ESP_OK) {
            wifi_set_integer(L, "clients", clients.num);
        }
    }
    lua_setfield(L, -2, "ap");
}

static int wifi_status(lua_State *L)
{
    const lua_module_wifi_config_t *context = wifi_context(L);
    wifi_manager_status_t status;
    esp_err_t err = wifi_manager_get_status(context->wifi, &status);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    lua_createtable(L, 0, 3);
    wifi_set_text(L, "mode", status.mode);
    wifi_push_sta(L, &status);
    wifi_push_ap(L, &status);
    return 1;
}

static int wifi_compare_rssi(const void *a, const void *b)
{
    const wifi_manager_scan_record_t *left = a, *right = b;
    return (int)right->rssi - (int)left->rssi;
}

// Keeps the strongest record of each named network; hidden networks cannot be joined by name.
static size_t wifi_dedupe(wifi_manager_scan_record_t *records, size_t count)
{
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!records[i].ssid[0]) {
            continue;
        }
        size_t j = 0;
        while (j < kept && strcmp(records[j].ssid, records[i].ssid)) {
            ++j;
        }
        if (j == kept) {
            records[kept++] = records[i];
        } else if (records[i].rssi > records[j].rssi) {
            records[j] = records[i];
        }
    }
    return kept;
}

static int wifi_scan(lua_State *L)
{
    const lua_module_wifi_config_t *context = wifi_context(L);
    uint32_t limit = wifi_opt_uint(L, 1, "limit", WIFI_SCAN_LIMIT_DEFAULT, 1, WIFI_SCAN_RECORDS_MAX);
    if (claw_lua_runtime_stop_requested(L)) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    // Userdata keeps the records owned by the Lua GC if building the result raises.
    wifi_manager_scan_record_t *records = lua_newuserdatauv(L, WIFI_SCAN_RECORDS_MAX * sizeof(*records), 0);
    uint16_t count = 0;
    esp_err_t err = wifi_manager_scan_aps(context->wifi, records, WIFI_SCAN_RECORDS_MAX, &count);
    claw_lua_runtime_check_interrupt(L);
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "Wi-Fi is starting, scanning or switching networks; retry later");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    size_t kept = wifi_dedupe(records, count);
    qsort(records, kept, sizeof(*records), wifi_compare_rssi);
    kept = kept < limit ? kept : limit;
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < kept; ++i) {
        lua_createtable(L, 0, 4);
        wifi_set_text(L, "ssid", records[i].ssid);
        wifi_set_integer(L, "rssi", records[i].rssi);
        wifi_set_integer(L, "channel", records[i].primary);
        wifi_set_text(L, "auth_mode", wifi_manager_auth_mode_name(records[i].authmode));
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_remove(L, -2);
    return 1;
}

static wifi_wait_t wifi_wait_step(lua_State *L, int64_t deadline_us)
{
    if (claw_lua_runtime_stop_requested(L)) {
        return WIFI_WAIT_CANCELLED;
    }
    int64_t remaining_ms = (deadline_us - esp_timer_get_time()) / 1000;
    if (remaining_ms <= 0) {
        return WIFI_WAIT_EXPIRED;
    }
    uint32_t step = remaining_ms < WIFI_POLL_MS ? (uint32_t)remaining_ms : WIFI_POLL_MS;
    if (claw_lua_wait_any_try(L, NULL, 0, step, NULL) == CLAW_LUA_WAIT_STOPPED) {
        return WIFI_WAIT_CANCELLED;
    }
    return WIFI_WAIT_CONTINUE;
}

static int wifi_wait_error(lua_State *L)
{
    claw_lua_runtime_check_interrupt(L);
    return claw_lua_module_error(L, "timeout", "the switch has not finished; check wifi.status() later");
}

static int wifi_apply_error(lua_State *L, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_WIFI_PASSWORD:
        return claw_lua_module_error(L, "auth_failed", "authentication failed. Check wifi.status() for the current network");
    case ESP_ERR_WIFI_SSID:
        return claw_lua_module_error(L, "not_found", "network not found. Check wifi.status() for the current network");
    case ESP_ERR_TIMEOUT:
        return claw_lua_module_error(L, "timeout", "no IP address in time. Check wifi.status() for the current network");
    default:
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
}

static int wifi_connect(lua_State *L)
{
    const lua_module_wifi_config_t *context = wifi_context(L);
    const lua_module_wifi_connector_t *connector = &context->connector;
    size_t ssid_len = 0;
    const char *ssid = luaL_checklstring(L, 1, &ssid_len);
    luaL_argcheck(L, ssid_len > 0 && ssid_len <= WIFI_SSID_MAX_LEN && strlen(ssid) == ssid_len, 1,
                  "ssid must be 1..32 bytes");
    size_t password_len = 0;
    const char *password = luaL_optlstring(L, 2, "", &password_len);
    bool password_valid = password_len == 0 || (password_len >= WIFI_PASSWORD_MIN_LEN && password_len <= WIFI_PASSWORD_MAX_LEN);
    luaL_argcheck(L, password_valid && strlen(password) == password_len, 2,
                  "password must be empty for an open network or 8..63 bytes");
    uint32_t timeout_ms = wifi_opt_uint(L, 3, "timeout_ms", WIFI_CONNECT_TIMEOUT_DEFAULT_MS,
                                        WIFI_CONNECT_TIMEOUT_MIN_MS, WIFI_CONNECT_TIMEOUT_MAX_MS);
    uint32_t budget_ms = claw_lua_runtime_remaining_ms(L, timeout_ms);
    if (budget_ms == 0) {
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    int64_t deadline_us = esp_timer_get_time() + (int64_t)budget_ms * 1000;

    uint32_t operation = 0;
    esp_err_t err = connector->submit(connector->ctx, ssid, password, &operation);
    if (err == ESP_ERR_INVALID_STATE) {
        return claw_lua_module_error(L, "busy", "another settings change is running; retry later");
    }
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    bool done = false;
    esp_err_t result = ESP_OK;
    while (true) {
        claw_lua_runtime_check_interrupt(L);
        if (connector->poll(connector->ctx, operation, &done, &result) != ESP_OK) {
            return claw_lua_module_error(L, "busy", "a later settings change replaced this switch");
        }
        if (done) {
            break;
        }
        wifi_wait_t wait = wifi_wait_step(L, deadline_us);
        if (wait != WIFI_WAIT_CONTINUE) {
            return wifi_wait_error(L);
        }
    }
    if (result != ESP_OK) {
        return wifi_apply_error(L, result);
    }
    // Unchanged settings are not applied again, so wait for the requested network itself.
    while (true) {
        claw_lua_runtime_check_interrupt(L);
        wifi_manager_status_t status;
        err = wifi_manager_get_status(context->wifi, &status);
        if (err != ESP_OK) {
            return claw_lua_module_error(L, "failed", esp_err_to_name(err));
        }
        if (status.sta_connected && !strcmp(status.sta_ssid, ssid)) {
            lua_createtable(L, 0, 2);
            wifi_set_text(L, "ssid", status.sta_ssid);
            wifi_set_text(L, "ip", status.sta_ip);
            return 1;
        }
        wifi_wait_t wait = wifi_wait_step(L, deadline_us);
        if (wait != WIFI_WAIT_CONTINUE) {
            return wifi_wait_error(L);
        }
    }
}

typedef struct {
    wifi_manager_event_id_t id;
    uint16_t reason;
} wifi_watch_event_t;

typedef struct {
    claw_lua_guard_t guard;
    wifi_manager_handle_t wifi;
    claw_lua_event_queue_handle_t queue;
} wifi_watch_t;

static void wifi_watch_cb(const wifi_manager_event_t *event, void *user_ctx)
{
    if (!event || !user_ctx) {
        return;
    }
    const wifi_watch_event_t item = {.id = event->id, .reason = event->reason};
    (void)claw_lua_event_queue_push(user_ctx, &item);
}

static const char *wifi_event_name(wifi_manager_event_id_t id)
{
    switch (id) {
    case WIFI_MANAGER_EVENT_STA_CONNECTED:    return "sta_connected";
    case WIFI_MANAGER_EVENT_STA_DISCONNECTED: return "sta_disconnected";
    case WIFI_MANAGER_EVENT_AP_STARTED:       return "ap_started";
    case WIFI_MANAGER_EVENT_AP_STOPPED:       return "ap_stopped";
    case WIFI_MANAGER_EVENT_CONFIG_APPLIED:   return "config_applied";
    default:                                  return "unknown";
    }
}

static void wifi_watch_close_impl(wifi_watch_t *watch)
{
    if (!watch->wifi) {
        return;
    }
    // Remove listener before deleting the queue so callbacks never touch freed memory.
    (void)wifi_manager_remove_listener(watch->wifi, wifi_watch_cb, watch->queue);
    claw_lua_event_queue_delete(watch->queue);
    watch->queue = NULL;
    watch->wifi = NULL;
}

static void wifi_watch_guard_release(claw_lua_guard_t *guard)
{
    wifi_watch_close_impl((wifi_watch_t *)guard);
}

static wifi_watch_t *wifi_check_watch(lua_State *L)
{
    wifi_watch_t *watch = luaL_checkudata(L, 1, WIFI_WATCH_METATABLE);
    if (!watch->wifi || !watch->queue) {
        luaL_error(L, "wifi watcher is closed");
    }
    return watch;
}

static int wifi_watch_take(lua_State *L)
{
    wifi_watch_t *watch = wifi_check_watch(L);
    wifi_watch_event_t item = {0};
    if (!claw_lua_event_queue_pop(watch->queue, &item)) {
        lua_pushboolean(L, false);
        return 1;
    }
    lua_createtable(L, 0, 2);
    wifi_set_text(L, "event", wifi_event_name(item.id));
    if (item.id == WIFI_MANAGER_EVENT_STA_DISCONNECTED) {
        wifi_set_integer(L, "reason", item.reason);
    }
    return 1;
}

static int wifi_watch_close(lua_State *L)
{
    wifi_watch_t *watch = luaL_checkudata(L, 1, WIFI_WATCH_METATABLE);
    claw_lua_guard_detach(&watch->guard);
    wifi_watch_close_impl(watch);
    return 0;
}

static bool wifi_watch_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    wifi_watch_t *watch = luaL_testudata(L, index, WIFI_WATCH_METATABLE);
    if (!watch || !watch->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(watch->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_wifi_watch_adapter = {
    .get_source = wifi_watch_get_source,
};

static int wifi_watch(lua_State *L)
{
    const lua_module_wifi_config_t *context = wifi_context(L);
    wifi_watch_t *watch = lua_newuserdata(L, sizeof(*watch));
    memset(watch, 0, sizeof(*watch));
    luaL_setmetatable(L, WIFI_WATCH_METATABLE);
    const claw_lua_event_queue_config_t cfg = {
        .capacity = WIFI_WATCH_QUEUE_CAPACITY,
        .item_size = sizeof(wifi_watch_event_t),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        .kind = WIFI_WATCH_METATABLE,
    };
    esp_err_t err = claw_lua_event_queue_create(NULL, &cfg, &watch->queue);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    err = wifi_manager_add_listener(context->wifi, wifi_watch_cb, watch->queue);
    if (err != ESP_OK) {
        claw_lua_event_queue_delete(watch->queue);
        watch->queue = NULL;
        return claw_lua_module_error(L, "failed", esp_err_to_name(err));
    }
    watch->wifi = context->wifi;
    claw_lua_guard_attach(L, &watch->guard, WIFI_WATCH_METATABLE, wifi_watch_guard_release);
    return 1;
}

int luaopen_wifi(lua_State *L)
{
    static const luaL_Reg watch_methods[] = {
        {"take", wifi_watch_take},
        {"close", wifi_watch_close},
        {NULL, NULL},
    };
    static const luaL_Reg funcs[] = {
        {"status", wifi_status},
        {"scan", wifi_scan},
        {"watch", wifi_watch},
        {NULL, NULL},
    };
    if (luaL_newmetatable(L, WIFI_WATCH_METATABLE)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        luaL_newlib(L, watch_methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, wifi_watch_close);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, wifi_watch_close);
        lua_setfield(L, -2, "__gc");
        claw_lua_wait_register_metatable(L, -1, &s_wifi_watch_adapter);
    }
    lua_pop(L, 1);
    const lua_module_wifi_config_t *context = wifi_context(L);
    luaL_newlib(L, funcs);
    if (context->connector.submit && context->connector.poll) {
        lua_pushcfunction(L, wifi_connect);
        lua_setfield(L, -2, "connect");
    }
    return 1;
}

esp_err_t lua_module_wifi_register(claw_lua_runtime_handle_t runtime, const lua_module_wifi_config_t *config)
{
    if (!config || !config->wifi) {
        return ESP_ERR_INVALID_ARG;
    }
    lua_module_wifi_config_t *context = malloc(sizeof(*context));
    if (!context) {
        return ESP_ERR_NO_MEM;
    }
    *context = *config;
    esp_err_t err = claw_lua_runtime_register_module(runtime, WIFI_MODULE_NAME, luaopen_wifi, context, free);
    if (err != ESP_OK) {
        free(context);
    }
    return err;
}

static esp_err_t lua_module_wifi_install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_wifi_register(runtime, ctx);
}

const claw_lua_module_desc_t lua_module_wifi_desc = {
    .id = WIFI_MODULE_NAME, .install = lua_module_wifi_install,
};
