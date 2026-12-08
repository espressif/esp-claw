/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_module_mosaico_modules.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "mosaico_module_mgr.h"

#define WATCHER_METATABLE "mosaico_modules.watcher"
#define WATCH_TIMEOUT_MAX_MS 60000U
#define SLOT_MASK(slot) (1U << (unsigned)(slot))
#define INITIAL_CHANGES (MOSAICO_MODULE_CHANGE_PRESENCE | MOSAICO_MODULE_CHANGE_DESCRIPTOR | \
                         MOSAICO_MODULE_CHANGE_OWNER | MOSAICO_MODULE_CHANGE_ERROR)

static const char *TAG = "lua_mosaico_modules";

typedef struct {
    mosaico_module_mgr_event_t event;
    mosaico_module_mgr_eeprom_v1_t previous_descriptor;
    bool has_previous_descriptor;
    bool initial;
} watcher_pending_event_t;

typedef struct {
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_storage;
    portMUX_TYPE wake_lock;
    claw_lua_waker_handle_t waker;
    atomic_bool has_pending;
    mosaico_module_subscription_t subscription;
    watcher_pending_event_t pending[MOSAICO_MODULE_MGR_SLOT_COUNT];
    mosaico_module_mgr_eeprom_v1_t last_valid[MOSAICO_MODULE_MGR_SLOT_COUNT];
    uint32_t seen_generation[MOSAICO_MODULE_MGR_SLOT_COUNT];
    uint32_t pending_mask;
    bool has_last_valid[MOSAICO_MODULE_MGR_SLOT_COUNT];
    bool initial_pending[MOSAICO_MODULE_MGR_SLOT_COUNT];
    bool subscribed;
} watcher_context_t;

static const char *module_error_code(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_FOUND:
        return "not_found";
    case ESP_ERR_TIMEOUT:
        return "timeout";
    case ESP_ERR_INVALID_STATE:
        return "unavailable";
    case ESP_ERR_NO_MEM:
        return "no_memory";
    case ESP_ERR_NOT_SUPPORTED:
        return "not_supported";
    default:
        return "hardware_error";
    }
}

static int push_module_error(lua_State *L, esp_err_t err)
{
    return claw_lua_module_error(L, module_error_code(err), esp_err_to_name(err));
}

static esp_err_t ensure_manager(void)
{
    return mosaico_module_mgr_init(NULL);
}

static bool slot_valid(mosaico_module_mgr_slot_t slot)
{
    return slot >= MOSAICO_MODULE_MGR_SLOT_LEFT && slot < MOSAICO_MODULE_MGR_SLOT_COUNT;
}

static mosaico_module_mgr_slot_t check_slot(lua_State *L, int index, bool allow_all)
{
    const char *name = luaL_checkstring(L, index);
    if (strcmp(name, "left") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_LEFT;
    }
    if (strcmp(name, "right") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_RIGHT;
    }
    if (allow_all && strcmp(name, "all") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_AUTO;
    }
    return (mosaico_module_mgr_slot_t)luaL_argerror(L, index,
                                                    allow_all ? "expected left, right, or all" : "expected left or right");
}

static const char *presence_name(mosaico_module_presence_t presence)
{
    switch (presence) {
    case MOSAICO_MODULE_PRESENCE_ABSENT:
        return "absent";
    case MOSAICO_MODULE_PRESENCE_PRESENT:
        return "present";
    default:
        return "unknown";
    }
}

static const char *descriptor_state_name(mosaico_module_descriptor_state_t state)
{
    switch (state) {
    case MOSAICO_MODULE_DESCRIPTOR_VALID:
        return "valid";
    case MOSAICO_MODULE_DESCRIPTOR_INVALID:
        return "invalid";
    default:
        return "unknown";
    }
}

static const char *owner_name(mosaico_module_owner_state_t owner)
{
    switch (owner) {
    case MOSAICO_MODULE_OWNER_CLAIMED:
        return "claimed";
    case MOSAICO_MODULE_OWNER_RESTORING:
        return "restoring";
    default:
        return "free";
    }
}

static const char *board_type_name(uint8_t type)
{
    switch ((mosaico_board_type_t)type) {
    case MOSAICO_BOARD_TYPE_CORE:
        return "core";
    case MOSAICO_BOARD_TYPE_POWER:
        return "power";
    case MOSAICO_BOARD_TYPE_DOCK:
        return "dock";
    case MOSAICO_BOARD_TYPE_HANDLE:
        return "handle";
    case MOSAICO_BOARD_TYPE_BALANCE_CAR:
        return "balance_car";
    case MOSAICO_BOARD_TYPE_DISPLAY:
        return "display";
    case MOSAICO_BOARD_TYPE_CAMERA:
        return "camera";
    case MOSAICO_BOARD_TYPE_SENSOR:
        return "sensor";
    case MOSAICO_BOARD_TYPE_IO_EXP:
        return "io_expansion";
    case MOSAICO_BOARD_TYPE_TOF:
        return "tof";
    case MOSAICO_BOARD_TYPE_MATRIX_LED:
        return "matrix_led";
    case MOSAICO_BOARD_TYPE_THERMAL:
        return "thermal";
    case MOSAICO_BOARD_TYPE_RELAY:
        return "relay";
    case MOSAICO_BOARD_TYPE_INTERACT:
        return "interaction";
    default:
        return "unknown";
    }
}

static const char *slot_error_code(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_CRC:
        return "invalid_crc";
    case ESP_ERR_INVALID_RESPONSE:
        return "invalid_descriptor";
    case ESP_ERR_INVALID_SIZE:
        return "invalid_size";
    case ESP_ERR_TIMEOUT:
        return "timeout";
    case ESP_ERR_INVALID_STATE:
        return "unavailable";
    default:
        return "hardware_error";
    }
}

static void push_hex(lua_State *L, const uint8_t *data, size_t length)
{
    static const char digits[] = "0123456789abcdef";
    char *text = lua_newuserdatauv(L, length * 2U + 1U, 0);
    for (size_t i = 0; i < length; ++i) {
        text[i * 2U] = digits[data[i] >> 4];
        text[i * 2U + 1U] = digits[data[i] & 0x0FU];
    }
    text[length * 2U] = '\0';
    lua_pushlstring(L, text, length * 2U);
    lua_remove(L, -2);
}

static void push_descriptor(lua_State *L, const mosaico_module_mgr_eeprom_v1_t *descriptor)
{
    const char *end = memchr(descriptor->board_name, '\0', sizeof(descriptor->board_name));
    const size_t name_length = end ? (size_t)(end - descriptor->board_name) : sizeof(descriptor->board_name);
    const size_t parameter_length = descriptor->param_length <= sizeof(descriptor->param_data) ?
                                    descriptor->param_length : sizeof(descriptor->param_data);

    lua_createtable(L, 0, 12);
    lua_pushstring(L, board_type_name(descriptor->board_type));
    lua_setfield(L, -2, "type");
    lua_pushinteger(L, descriptor->board_type);
    lua_setfield(L, -2, "type_id");
    lua_pushinteger(L, descriptor->board_id);
    lua_setfield(L, -2, "board_id");
    lua_pushlstring(L, descriptor->board_name, name_length);
    lua_setfield(L, -2, "board_name");
    lua_pushinteger(L, descriptor->vendor_id);
    lua_setfield(L, -2, "vendor_id");
    lua_pushinteger(L, descriptor->hw_version);
    lua_setfield(L, -2, "hardware_version");
    lua_pushinteger(L, descriptor->sw_version);
    lua_setfield(L, -2, "software_version");
    lua_pushinteger(L, descriptor->board_flags);
    lua_setfield(L, -2, "flags");
    lua_pushinteger(L, descriptor->serial_number);
    lua_setfield(L, -2, "serial_number");

    lua_createtable(L, 0, 3);
    lua_pushinteger(L, descriptor->manufacture_date);
    lua_setfield(L, -2, "date");
    lua_pushinteger(L, descriptor->batch_number);
    lua_setfield(L, -2, "batch_number");
    lua_pushinteger(L, descriptor->factory_id);
    lua_setfield(L, -2, "factory_id");
    lua_setfield(L, -2, "manufacturing");

    lua_createtable(L, 0, 3);
    lua_pushinteger(L, descriptor->param_version);
    lua_setfield(L, -2, "version");
    lua_pushinteger(L, parameter_length);
    lua_setfield(L, -2, "length");
    push_hex(L, descriptor->param_data, parameter_length);
    lua_setfield(L, -2, "data_hex");
    lua_setfield(L, -2, "parameters");
}

static void push_slot_info(lua_State *L, const mosaico_module_mgr_info_t *info)
{
    lua_createtable(L, 0, 8);
    lua_pushstring(L, mosaico_module_mgr_slot_to_name(info->slot));
    lua_setfield(L, -2, "slot");
    lua_pushinteger(L, info->generation);
    lua_setfield(L, -2, "generation");
    lua_pushstring(L, presence_name(info->presence));
    lua_setfield(L, -2, "presence");
    lua_pushstring(L, descriptor_state_name(info->descriptor_state));
    lua_setfield(L, -2, "descriptor_state");
    lua_pushstring(L, owner_name(info->owner_state));
    lua_setfield(L, -2, "owner");
    lua_pushinteger(L, info->eeprom_addr);
    lua_setfield(L, -2, "eeprom_address");

    if (info->descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID) {
        push_descriptor(L, &info->eeprom);
        lua_setfield(L, -2, "descriptor");
    }
    if (info->last_error != ESP_OK) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, slot_error_code(info->last_error));
        lua_setfield(L, -2, "code");
        lua_pushstring(L, esp_err_to_name(info->last_error));
        lua_setfield(L, -2, "native");
        lua_setfield(L, -2, "last_error");
    }
}

static void watcher_store_locked(watcher_context_t *watcher, const mosaico_module_mgr_info_t *info,
                                 uint32_t changes, bool initial)
{
    const unsigned slot = (unsigned)info->slot;
    const uint32_t mask = SLOT_MASK(slot);
    watcher_pending_event_t *pending = &watcher->pending[slot];
    if ((watcher->pending_mask & mask) && pending->event.info.generation > info->generation) {
        return;
    }
    if ((watcher->pending_mask & mask) && pending->event.info.generation == info->generation && initial) {
        return;
    }

    pending->has_previous_descriptor = false;
    if ((changes & MOSAICO_MODULE_CHANGE_PRESENCE) && info->presence == MOSAICO_MODULE_PRESENCE_ABSENT &&
            watcher->has_last_valid[slot]) {
        pending->previous_descriptor = watcher->last_valid[slot];
        pending->has_previous_descriptor = true;
        watcher->has_last_valid[slot] = false;
    }
    if (info->descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID) {
        watcher->last_valid[slot] = info->eeprom;
        watcher->has_last_valid[slot] = true;
    }

    pending->event.changes = changes;
    pending->event.info = *info;
    pending->initial = initial || watcher->initial_pending[slot];
    watcher->seen_generation[slot] = info->generation;
    watcher->pending_mask |= mask;
    atomic_store(&watcher->has_pending, true);
}

static bool watcher_wait_ready(void *ctx)
{
    const watcher_context_t *watcher = ctx;
    return watcher && atomic_load(&watcher->has_pending);
}

static void watcher_wait_bind(void *ctx, claw_lua_wait_node_t *node)
{
    watcher_context_t *watcher = ctx;
    claw_lua_waker_handle_t incoming = node ? node->waker : NULL;
    if (incoming) {
        claw_lua_waker_retain(incoming);
    }
    portENTER_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_handle_t old = watcher->waker;
    watcher->waker = incoming;
    portEXIT_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_release(old);
}

static void watcher_wait_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    watcher_context_t *watcher = ctx;
    claw_lua_waker_handle_t expected = node ? node->waker : NULL;
    claw_lua_waker_handle_t old = NULL;
    portENTER_CRITICAL(&watcher->wake_lock);
    if (!expected || watcher->waker == expected) {
        old = watcher->waker;
        watcher->waker = NULL;
    }
    portEXIT_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_release(old);
}

static const claw_lua_wait_ops_t s_watcher_wait_ops = {
    .ready = watcher_wait_ready,
    .bind = watcher_wait_bind,
    .unbind = watcher_wait_unbind,
};

static void watcher_wake(watcher_context_t *watcher)
{
    portENTER_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_handle_t waker = watcher->waker;
    if (waker) {
        claw_lua_waker_retain(waker);
    }
    portEXIT_CRITICAL(&watcher->wake_lock);
    if (waker) {
        claw_lua_waker_wake(waker);
        claw_lua_waker_release(waker);
    }
}

static void watcher_event_callback(const mosaico_module_mgr_event_t *event, void *user_data)
{
    watcher_context_t *watcher = user_data;
    if (!watcher || !event || !slot_valid(event->info.slot)) {
        return;
    }
    xSemaphoreTake(watcher->lock, portMAX_DELAY);
    watcher_store_locked(watcher, &event->info, event->changes, false);
    xSemaphoreGive(watcher->lock);
    watcher_wake(watcher);
}

static void watcher_destroy(watcher_context_t *watcher)
{
    if (!watcher) {
        return;
    }
    portENTER_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_handle_t old = watcher->waker;
    watcher->waker = NULL;
    portEXIT_CRITICAL(&watcher->wake_lock);
    claw_lua_waker_release(old);
    vSemaphoreDelete(watcher->lock);
    free(watcher);
}

static esp_err_t watcher_unsubscribe(watcher_context_t *watcher)
{
    if (!watcher || !watcher->subscribed) {
        return ESP_OK;
    }
    esp_err_t err = mosaico_module_mgr_unsubscribe(&watcher->subscription);
    if (err == ESP_OK) {
        watcher->subscribed = false;
    }
    return err;
}

static watcher_context_t **check_watcher_slot(lua_State *L)
{
    return luaL_checkudata(L, 1, WATCHER_METATABLE);
}

static int lua_watcher_close(lua_State *L)
{
    watcher_context_t **slot = check_watcher_slot(L);
    if (!*slot) {
        lua_pushboolean(L, true);
        return 1;
    }
    esp_err_t err = watcher_unsubscribe(*slot);
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    watcher_destroy(*slot);
    *slot = NULL;
    lua_pushboolean(L, true);
    return 1;
}

static int lua_watcher_gc(lua_State *L)
{
    watcher_context_t **slot = check_watcher_slot(L);
    if (!*slot) {
        return 0;
    }
    esp_err_t err = watcher_unsubscribe(*slot);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Watcher cleanup failed; retaining callback context: %s", esp_err_to_name(err));
        *slot = NULL;
        return 0;
    }
    watcher_destroy(*slot);
    *slot = NULL;
    return 0;
}

static bool watcher_pop(watcher_context_t *watcher, watcher_pending_event_t *out_event)
{
    bool found = false;
    xSemaphoreTake(watcher->lock, portMAX_DELAY);
    for (unsigned slot = 0; slot < MOSAICO_MODULE_MGR_SLOT_COUNT; ++slot) {
        const uint32_t mask = SLOT_MASK(slot);
        if (watcher->pending_mask & mask) {
            *out_event = watcher->pending[slot];
            watcher->pending_mask &= ~mask;
            watcher->initial_pending[slot] = false;
            found = true;
            break;
        }
    }
    atomic_store(&watcher->has_pending, watcher->pending_mask != 0);
    xSemaphoreGive(watcher->lock);
    return found;
}

static void push_changes(lua_State *L, uint32_t changes)
{
    lua_createtable(L, 4, 0);
    lua_Integer index = 1;
    if (changes & MOSAICO_MODULE_CHANGE_PRESENCE) {
        lua_pushstring(L, "presence");
        lua_rawseti(L, -2, index++);
    }
    if (changes & MOSAICO_MODULE_CHANGE_DESCRIPTOR) {
        lua_pushstring(L, "descriptor");
        lua_rawseti(L, -2, index++);
    }
    if (changes & MOSAICO_MODULE_CHANGE_OWNER) {
        lua_pushstring(L, "owner");
        lua_rawseti(L, -2, index++);
    }
    if (changes & MOSAICO_MODULE_CHANGE_ERROR) {
        lua_pushstring(L, "error");
        lua_rawseti(L, -2, index);
    }
}

static void push_watcher_event(lua_State *L, const watcher_pending_event_t *event)
{
    lua_createtable(L, 0, 6);
    lua_pushstring(L, mosaico_module_mgr_slot_to_name(event->event.info.slot));
    lua_setfield(L, -2, "slot");
    lua_pushinteger(L, event->event.info.generation);
    lua_setfield(L, -2, "generation");
    lua_pushboolean(L, event->initial);
    lua_setfield(L, -2, "initial");
    push_changes(L, event->event.changes);
    lua_setfield(L, -2, "changes");
    push_slot_info(L, &event->event.info);
    lua_setfield(L, -2, "current");
    if (event->has_previous_descriptor) {
        push_descriptor(L, &event->previous_descriptor);
        lua_setfield(L, -2, "previous_descriptor");
    }
}

static int lua_watcher_next(lua_State *L)
{
    watcher_context_t **slot = check_watcher_slot(L);
    if (!*slot) {
        return claw_lua_module_error(L, "closed", "watcher is closed");
    }
    lua_Integer requested = luaL_optinteger(L, 2, 0);
    luaL_argcheck(L, requested >= 0 && requested <= WATCH_TIMEOUT_MAX_MS, 2, "timeout_ms must be 0..60000");

    watcher_pending_event_t *event = lua_newuserdatauv(L, sizeof(*event), 0);
    const claw_lua_wait_source_t src = {
        .ops = &s_watcher_wait_ops,
        .ctx = *slot,
    };

    while (!watcher_pop(*slot, event)) {
        if (claw_lua_runtime_stop_requested(L)) {
            return claw_lua_module_error(L, "cancelled", "Lua job was stopped");
        }
        if (requested == 0) {
            return claw_lua_module_error(L, "timeout", "no module change is pending");
        }
        claw_lua_wait_result_t res = claw_lua_wait_one_try(L, &src, (uint32_t)requested);
        if (res == CLAW_LUA_WAIT_STOPPED) {
            return claw_lua_module_error(L, "cancelled", "Lua job was stopped");
        }
        if (res == CLAW_LUA_WAIT_TIMEOUT) {
            return claw_lua_module_error(L, "timeout", "module change wait timed out");
        }
    }

    push_watcher_event(L, event);
    lua_remove(L, -2);
    return 1;
}

static int lua_modules_get(lua_State *L)
{
    const mosaico_module_mgr_slot_t slot = check_slot(L, 1, false);
    esp_err_t err = ensure_manager();
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    mosaico_module_mgr_info_t *info = lua_newuserdatauv(L, sizeof(*info), 0);
    memset(info, 0, sizeof(*info));
    err = mosaico_module_mgr_get_info(slot, info);
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    push_slot_info(L, info);
    lua_remove(L, -2);
    return 1;
}

static int lua_modules_list(lua_State *L)
{
    esp_err_t err = ensure_manager();
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    mosaico_module_mgr_info_t *info = lua_newuserdatauv(L, sizeof(*info), 0);
    memset(info, 0, sizeof(*info));

    lua_createtable(L, MOSAICO_MODULE_MGR_SLOT_COUNT, 0);
    for (int slot = MOSAICO_MODULE_MGR_SLOT_LEFT; slot < MOSAICO_MODULE_MGR_SLOT_COUNT; ++slot) {
        err = mosaico_module_mgr_get_info((mosaico_module_mgr_slot_t)slot, info);
        if (err != ESP_OK) {
            return push_module_error(L, err);
        }
        push_slot_info(L, info);
        lua_rawseti(L, -2, slot + 1);
    }
    lua_remove(L, -2);
    return 1;
}

static int lua_modules_rescan(lua_State *L)
{
    mosaico_module_mgr_slot_t slot = MOSAICO_MODULE_MGR_SLOT_AUTO;
    if (!lua_isnoneornil(L, 1)) {
        slot = check_slot(L, 1, true);
    }
    esp_err_t err = ensure_manager();
    if (err == ESP_OK) {
        err = mosaico_module_mgr_request_rescan(slot);
    }
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    lua_pushboolean(L, true);
    return 1;
}

static bool watch_initial_option(lua_State *L)
{
    if (lua_isnoneornil(L, 1)) {
        return true;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushnil(L);
    while (lua_next(L, 1)) {
        const char *key = luaL_checkstring(L, -2);
        luaL_argcheck(L, strcmp(key, "initial") == 0, 1, "unknown watch option");
        lua_pop(L, 1);
    }
    lua_getfield(L, 1, "initial");
    const bool initial = lua_isnil(L, -1) ? true : lua_toboolean(L, -1);
    luaL_argcheck(L, lua_isnil(L, -1) || lua_isboolean(L, -1), 1, "initial must be a boolean");
    lua_pop(L, 1);
    return initial;
}

static watcher_context_t *watcher_create(void)
{
    watcher_context_t *watcher = calloc(1, sizeof(*watcher));
    if (!watcher) {
        return NULL;
    }
    watcher->wake_lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    atomic_init(&watcher->has_pending, false);
    watcher->lock = xSemaphoreCreateMutexStatic(&watcher->lock_storage);
    if (!watcher->lock) {
        free(watcher);
        return NULL;
    }
    return watcher;
}

static int lua_modules_watch(lua_State *L)
{
    const bool initial = watch_initial_option(L);
    esp_err_t err = ensure_manager();
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    watcher_context_t **slot = lua_newuserdatauv(L, sizeof(*slot), 0);
    *slot = NULL;
    luaL_getmetatable(L, WATCHER_METATABLE);
    lua_setmetatable(L, -2);
    watcher_context_t *watcher = watcher_create();
    if (!watcher) {
        lua_pop(L, 1);
        return claw_lua_module_error(L, "no_memory", "cannot allocate module watcher");
    }
    *slot = watcher;
    if (initial) {
        for (int index = MOSAICO_MODULE_MGR_SLOT_LEFT; index < MOSAICO_MODULE_MGR_SLOT_COUNT; ++index) {
            watcher->initial_pending[index] = true;
        }
    }

    err = mosaico_module_mgr_subscribe(watcher_event_callback, watcher, &watcher->subscription);
    if (err != ESP_OK) {
        watcher_destroy(watcher);
        *slot = NULL;
        lua_pop(L, 1);
        return claw_lua_module_error(L, err == ESP_ERR_NO_MEM ? "busy" : module_error_code(err), esp_err_to_name(err));
    }
    watcher->subscribed = true;

    mosaico_module_mgr_info_t *info = calloc(1, sizeof(*info));
    if (!info) {
        err = ESP_ERR_NO_MEM;
    }
    for (int index = MOSAICO_MODULE_MGR_SLOT_LEFT; err == ESP_OK && index < MOSAICO_MODULE_MGR_SLOT_COUNT; ++index) {
        err = mosaico_module_mgr_get_info((mosaico_module_mgr_slot_t)index, info);
        if (err == ESP_OK) {
            xSemaphoreTake(watcher->lock, portMAX_DELAY);
            if (info->generation >= watcher->seen_generation[index]) {
                if (initial) {
                    watcher_store_locked(watcher, info, INITIAL_CHANGES, true);
                } else {
                    watcher->seen_generation[index] = info->generation;
                    if (info->descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID) {
                        watcher->last_valid[index] = info->eeprom;
                        watcher->has_last_valid[index] = true;
                    }
                }
            }
            xSemaphoreGive(watcher->lock);
        }
    }
    free(info);
    if (err != ESP_OK) {
        esp_err_t unsubscribe_err = watcher_unsubscribe(watcher);
        if (unsubscribe_err == ESP_OK) {
            watcher_destroy(watcher);
        } else {
            ESP_LOGE(TAG, "Watcher rollback failed; retaining callback context: %s", esp_err_to_name(unsubscribe_err));
        }
        *slot = NULL;
        lua_pop(L, 1);
        return push_module_error(L, err);
    }
    if (initial) {
        watcher_wake(watcher);
    }
    return 1;
}

static bool watcher_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    watcher_context_t **slot = luaL_testudata(L, index, WATCHER_METATABLE);
    if (!slot || !*slot) {
        return false;
    }
    out->ops = &s_watcher_wait_ops;
    out->ctx = *slot;
    return true;
}

static const claw_lua_wait_adapter_t s_watcher_wait_adapter = {
    .get_source = watcher_get_source,
};

static void register_watcher_metatable(lua_State *L)
{
    if (luaL_newmetatable(L, WATCHER_METATABLE)) {
        lua_pushcfunction(L, lua_watcher_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, lua_watcher_close);
        lua_setfield(L, -2, "__close");
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        lua_newtable(L);
        lua_pushcfunction(L, lua_watcher_next);
        lua_setfield(L, -2, "next");
        lua_pushcfunction(L, lua_watcher_close);
        lua_setfield(L, -2, "close");
        lua_setfield(L, -2, "__index");
        claw_lua_wait_register_metatable(L, -1, &s_watcher_wait_adapter);
    }
    lua_pop(L, 1);
}

int luaopen_mosaico_modules(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"get", lua_modules_get},
        {"list", lua_modules_list},
        {"rescan", lua_modules_rescan},
        {"watch", lua_modules_watch},
        {NULL, NULL},
    };
    register_watcher_metatable(L);
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_mosaico_modules_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "mosaico_modules", luaopen_mosaico_modules, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_mosaico_modules_desc, "mosaico_modules", lua_module_mosaico_modules_register);
