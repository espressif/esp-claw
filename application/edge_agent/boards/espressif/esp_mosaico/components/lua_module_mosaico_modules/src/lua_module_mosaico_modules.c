/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_module_mosaico_modules.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp_mosaico.h"
#include "bsp/power.h"
#include "bsp/subboard.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "mosaico_module_mgr.h"

#define WATCHER_METATABLE    "mosaico_modules.watcher"
#define LEASE_METATABLE      "mosaico_modules.lease"
#define WATCH_TIMEOUT_MAX_MS 60000U
#define CLAIM_TIMEOUT_MAX_MS 60000U
#define CLAIM_SLICE_MS       50U
#define CLAIM_POLL_MS        20U
#define SLOT_MASK(slot)      (1U << (unsigned)(slot))
#define INITIAL_CHANGES      (MOSAICO_MODULE_CHANGE_PRESENCE | MOSAICO_MODULE_CHANGE_DESCRIPTOR | \
                              MOSAICO_MODULE_CHANGE_OWNER | MOSAICO_MODULE_CHANGE_ERROR)

/* Education kit board type IDs compatible with older mosaico_module_mgr headers. */
#define MOSAICO_BOARD_TYPE_ID_KEY_ARRAY     0x20U
#define MOSAICO_BOARD_TYPE_ID_ROTARY_KNOB   0x21U
#define MOSAICO_BOARD_TYPE_ID_LIGHTING_CTRL 0x22U
#define MOSAICO_BOARD_TYPE_ID_SIDE_POWER    0x23U
#define MOSAICO_BOARD_TYPE_ID_TOUCH_EXP     0x24U
#define MOSAICO_BOARD_TYPE_ID_MOTION_CTRL   0x25U
#define MOSAICO_BOARD_TYPE_ID_IR_ENV        0x26U
#define MOSAICO_BOARD_TYPE_ID_DRIVE_GEN     0x27U
#define MOSAICO_BOARD_TYPE_ID_DUAL_NFC      0x28U

#define SUBBOARD_RIGHT_PIN13_GPIO 59
#define SUBBOARD_RIGHT_PIN15_GPIO 58
#define SUBBOARD_LEFT_PIN13_GPIO  33
#define SUBBOARD_LEFT_PIN15_GPIO  34

static const char *TAG = "lua_mosaico_modules";

typedef struct {
    uint8_t id;
    const char *name;
} board_type_entry_t;

typedef struct {
    const char *name;
    int left_gpio;
} connector_pin_entry_t;

static const board_type_entry_t s_board_types[] = {
    {MOSAICO_BOARD_TYPE_CORE,             "core"},
    {MOSAICO_BOARD_TYPE_POWER,            "power"},
    {MOSAICO_BOARD_TYPE_DOCK,             "dock"},
    {MOSAICO_BOARD_TYPE_HANDLE,           "handle"},
    {MOSAICO_BOARD_TYPE_BALANCE_CAR,      "balance_car"},
    {MOSAICO_BOARD_TYPE_DISPLAY,          "display"},
    {MOSAICO_BOARD_TYPE_CAMERA,           "camera"},
    {MOSAICO_BOARD_TYPE_SENSOR,           "sensor"},
    {MOSAICO_BOARD_TYPE_IO_EXP,           "io_expansion"},
    {MOSAICO_BOARD_TYPE_TOF,              "tof"},
    {MOSAICO_BOARD_TYPE_MATRIX_LED,       "matrix_led"},
    {MOSAICO_BOARD_TYPE_THERMAL,          "thermal"},
    {MOSAICO_BOARD_TYPE_RELAY,            "relay"},
    {MOSAICO_BOARD_TYPE_INTERACT,         "interaction"},
    {MOSAICO_BOARD_TYPE_ID_KEY_ARRAY,     "key_array"},
    {MOSAICO_BOARD_TYPE_ID_ROTARY_KNOB,   "rotary_knob"},
    {MOSAICO_BOARD_TYPE_ID_LIGHTING_CTRL, "lighting_ctrl"},
    {MOSAICO_BOARD_TYPE_ID_SIDE_POWER,    "side_power"},
    {MOSAICO_BOARD_TYPE_ID_TOUCH_EXP,     "touch_exp"},
    {MOSAICO_BOARD_TYPE_ID_MOTION_CTRL,   "motion_ctrl"},
    {MOSAICO_BOARD_TYPE_ID_IR_ENV,        "ir_env"},
    {MOSAICO_BOARD_TYPE_ID_DRIVE_GEN,     "drive_gen"},
    {MOSAICO_BOARD_TYPE_ID_DUAL_NFC,      "dual_nfc"},
};

/* Canonical left-slot GPIOs keyed by schematic header pin name (H1..H13, H15). */
static const connector_pin_entry_t s_connector_pins[] = {
    {"h1",  55},
    {"h2",  53},
    {"h3",  19},
    {"h4",  48},
    {"h5",  18},
    {"h6",  13},
    {"h7",  17},
    {"h8",  12},
    {"h9",  16},
    {"h10", 14},
    {"h11", 15},
    {"h12", 4},
    {"h13", SUBBOARD_LEFT_PIN13_GPIO},
    {"h15", SUBBOARD_LEFT_PIN15_GPIO},
};

typedef struct {
    claw_lua_guard_t guard;
    mosaico_module_lease_t lease;
    bool active;
} lease_userdata_t;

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

static mosaico_module_mgr_slot_t parse_claim_slot(lua_State *L, int val_index, int arg_index)
{
    if (lua_type(L, val_index) != LUA_TSTRING) {
        return (mosaico_module_mgr_slot_t)luaL_argerror(L, arg_index, "slot must be left, right, or auto");
    }
    const char *name = lua_tostring(L, val_index);
    if (strcmp(name, "left") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_LEFT;
    }
    if (strcmp(name, "right") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_RIGHT;
    }
    if (strcmp(name, "auto") == 0) {
        return MOSAICO_MODULE_MGR_SLOT_AUTO;
    }
    return (mosaico_module_mgr_slot_t)luaL_argerror(L, arg_index, "expected left, right, or auto");
}

static uint8_t parse_board_type(lua_State *L, int val_index, int arg_index)
{
    const int ltype = lua_type(L, val_index);
    if (ltype == LUA_TSTRING) {
        const char *name = lua_tostring(L, val_index);
        for (size_t i = 0; i < sizeof(s_board_types) / sizeof(s_board_types[0]); ++i) {
            if (strcmp(s_board_types[i].name, name) == 0) {
                return s_board_types[i].id;
            }
        }
        return (uint8_t)luaL_argerror(L, arg_index, "unknown board type");
    }
    if (lua_isinteger(L, val_index)) {
        const lua_Integer id = lua_tointeger(L, val_index);
        if (id >= 0 && id <= UINT8_MAX) {
            return (uint8_t)id;
        }
        return (uint8_t)luaL_argerror(L, arg_index, "board type id must be 0..255");
    }
    return (uint8_t)luaL_argerror(L, arg_index, "type must be a board type string or 0..255 integer");
}

static int map_slot_gpio(mosaico_module_mgr_slot_t slot, int left_gpio)
{
    if (slot != MOSAICO_MODULE_MGR_SLOT_RIGHT) {
        return left_gpio;
    }
    /* Older esp-mosaico-bsp pins omit H13/H15 console mirrors; fill them in explicitly. */
    if (left_gpio == SUBBOARD_LEFT_PIN13_GPIO) {
        return SUBBOARD_RIGHT_PIN13_GPIO;
    }
    if (left_gpio == SUBBOARD_LEFT_PIN15_GPIO) {
        return SUBBOARD_RIGHT_PIN15_GPIO;
    }
    return (int)bsp_subboard_map_gpio(BSP_SUBBOARD_SLOT_RIGHT, (gpio_num_t)left_gpio);
}

static int subboard_i2c_port(void)
{
    bsp_board_variant_t variant = BSP_BOARD_VARIANT_V1_2;
    if (bsp_board_variant_get(&variant) == ESP_OK && variant == BSP_BOARD_VARIANT_V1_0) {
        return (int)BSP_SUBBOARD_I2C_PORT_V1_0;
    }
    return (int)BSP_SUBBOARD_I2C_PORT_V1_2;
}

static const char *subboard_board_variant_name(void)
{
    bsp_board_variant_t variant = BSP_BOARD_VARIANT_V1_2;
    if (bsp_board_variant_get(&variant) == ESP_OK && variant == BSP_BOARD_VARIANT_V1_0) {
        return "v1.0";
    }
    return "v1.2";
}

static void push_slot_pins(lua_State *L, mosaico_module_mgr_slot_t slot)
{
    const size_t pin_count = sizeof(s_connector_pins) / sizeof(s_connector_pins[0]);
    lua_createtable(L, 0, (int)pin_count);
    for (size_t i = 0; i < pin_count; ++i) {
        lua_pushinteger(L, map_slot_gpio(slot, s_connector_pins[i].left_gpio));
        lua_setfield(L, -2, s_connector_pins[i].name);
    }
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
    for (size_t i = 0; i < sizeof(s_board_types) / sizeof(s_board_types[0]); ++i) {
        if (s_board_types[i].id == type) {
            return s_board_types[i].name;
        }
    }
    return "unknown";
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
    lua_createtable(L, 0, 15);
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

    lua_pushstring(L, subboard_board_variant_name());
    lua_setfield(L, -2, "board_variant");
    lua_pushinteger(L, subboard_i2c_port());
    lua_setfield(L, -2, "i2c_port");
    lua_pushinteger(L, BSP_SUBBOARD_I2C_SDA);
    lua_setfield(L, -2, "i2c_sda");
    lua_pushinteger(L, BSP_SUBBOARD_I2C_SCL);
    lua_setfield(L, -2, "i2c_scl");

    if (slot_valid(info->slot)) {
        bsp_subboard_slot_config_t slot_cfg = {0};
        if (bsp_subboard_get_slot_config((bsp_subboard_slot_t)info->slot, &slot_cfg) == ESP_OK) {
            lua_pushinteger(L, slot_cfg.address_select_gpio);
            lua_setfield(L, -2, "address_select_gpio");
            lua_pushboolean(L, slot_cfg.rotated_180);
            lua_setfield(L, -2, "rotated_180");
        }
        push_slot_pins(L, info->slot);
        lua_setfield(L, -2, "pins");
    }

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

static esp_err_t lease_release_internal(lease_userdata_t *ud)
{
    if (!ud || !ud->active) {
        return ESP_OK;
    }
    esp_err_t err = mosaico_module_mgr_release(&ud->lease);
    if (err == ESP_OK) {
        claw_lua_guard_detach(&ud->guard);
        ud->active = false;
        ud->lease = (mosaico_module_lease_t) {
            0
        };
    } else {
        ESP_LOGE(TAG, "Lease release failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void lease_guard_release(claw_lua_guard_t *guard)
{
    lease_userdata_t *ud = (lease_userdata_t *)((char *)guard - offsetof(lease_userdata_t, guard));
    if (!ud->active) {
        return;
    }
    esp_err_t err = mosaico_module_mgr_release(&ud->lease);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Lease guard cleanup failed: %s", esp_err_to_name(err));
    }
    ud->active = false;
    ud->lease = (mosaico_module_lease_t) {
        0
    };
}

static lease_userdata_t *check_lease(lua_State *L)
{
    return luaL_checkudata(L, 1, LEASE_METATABLE);
}

static int lua_lease_release(lua_State *L)
{
    lease_userdata_t *ud = check_lease(L);
    esp_err_t err = lease_release_internal(ud);
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    lua_pushboolean(L, true);
    return 1;
}

static int lua_lease_gc(lua_State *L)
{
    lease_userdata_t *ud = check_lease(L);
    if (!ud->active) {
        return 0;
    }
    esp_err_t err = mosaico_module_mgr_release(&ud->lease);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Lease GC release failed: %s", esp_err_to_name(err));
    }
    claw_lua_guard_detach(&ud->guard);
    ud->active = false;
    ud->lease = (mosaico_module_lease_t) {
        0
    };
    return 0;
}

static int lua_lease_info(lua_State *L)
{
    lease_userdata_t *ud = check_lease(L);
    if (!ud->active) {
        return claw_lua_module_error(L, "closed", "lease is released");
    }
    mosaico_module_mgr_info_t *info = lua_newuserdatauv(L, sizeof(*info), 0);
    memset(info, 0, sizeof(*info));
    esp_err_t err = mosaico_module_mgr_get_info(ud->lease.slot, info);
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }
    push_slot_info(L, info);
    lua_remove(L, -2);
    return 1;
}

static int lua_lease_map_gpio(lua_State *L)
{
    lease_userdata_t *ud = check_lease(L);
    const lua_Integer left_gpio = luaL_checkinteger(L, 2);
    luaL_argcheck(L, left_gpio >= 0 && left_gpio <= INT_MAX, 2, "gpio must be non-negative");
    if (!ud->active) {
        return claw_lua_module_error(L, "closed", "lease is released");
    }
    lua_pushinteger(L, map_slot_gpio(ud->lease.slot, (int)left_gpio));
    return 1;
}

static int lua_modules_map_gpio(lua_State *L)
{
    const mosaico_module_mgr_slot_t slot = check_slot(L, 1, false);
    const lua_Integer left_gpio = luaL_checkinteger(L, 2);
    luaL_argcheck(L, left_gpio >= 0 && left_gpio <= INT_MAX, 2, "gpio must be non-negative");
    lua_pushinteger(L, map_slot_gpio(slot, (int)left_gpio));
    return 1;
}

static bool is_allowed_claim_key(const char *key)
{
    static const char *const s_claim_keys[] = {
        "slot", "type", "board_id", "timeout_ms",
        "allow_invalid_descriptor", "use_slot_control_gpio", "probe_while_claimed",
    };
    for (size_t i = 0; i < sizeof(s_claim_keys) / sizeof(s_claim_keys[0]); ++i) {
        if (strcmp(s_claim_keys[i], key) == 0) {
            return true;
        }
    }
    return false;
}

static bool opt_claim_bool(lua_State *L, int table_idx, const char *name)
{
    lua_getfield(L, table_idx, name);
    luaL_argcheck(L, lua_isnil(L, -1) || lua_isboolean(L, -1), table_idx, "claim flag must be a boolean");
    const bool value = !lua_isnil(L, -1) && lua_toboolean(L, -1);
    lua_pop(L, 1);
    return value;
}

static bool claim_slot_by_board_id(const mosaico_module_mgr_claim_config_t *cfg, uint16_t board_id,
                                   mosaico_module_lease_t *out_lease, esp_err_t *out_err)
{
    const bool clears_descriptor = (cfg->flags & MOSAICO_MODULE_CLAIM_USE_SLOT_CONTROL_GPIO) != 0 &&
                                   (cfg->flags & MOSAICO_MODULE_CLAIM_PROBE_WHILE_CLAIMED) == 0;
    mosaico_module_mgr_info_t info = {0};
    for (int i = MOSAICO_MODULE_MGR_SLOT_LEFT; i < MOSAICO_MODULE_MGR_SLOT_COUNT; ++i) {
        const mosaico_module_mgr_slot_t slot =
            (cfg->slot == MOSAICO_MODULE_MGR_SLOT_AUTO) ? (mosaico_module_mgr_slot_t)i : cfg->slot;
        esp_err_t err = mosaico_module_mgr_get_info(slot, &info);
        if (err != ESP_OK) {
            *out_err = err;
            return false;
        }
        if (info.presence == MOSAICO_MODULE_PRESENCE_PRESENT &&
                info.descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID &&
                info.owner_state == MOSAICO_MODULE_OWNER_FREE &&
                info.eeprom.board_type == (uint8_t)cfg->expected_type &&
                info.eeprom.board_id == board_id) {
            const uint32_t expected_gen = info.generation;
            mosaico_module_mgr_claim_config_t direct = *cfg;
            direct.slot = slot;
            direct.timeout_ms = 0;
            err = mosaico_module_mgr_claim(&direct, out_lease);
            if (err == ESP_OK) {
                const bool post_ok = mosaico_module_mgr_get_info(out_lease->slot, &info) == ESP_OK &&
                                     (clears_descriptor ? (info.generation == expected_gen + 1U) :
                                      (info.descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID &&
                                       info.eeprom.board_type == (uint8_t)cfg->expected_type &&
                                       info.eeprom.board_id == board_id));
                if (post_ok) {
                    *out_err = ESP_OK;
                    return true;
                }
                (void)mosaico_module_mgr_release(out_lease);
                *out_lease = (mosaico_module_lease_t) {
                    0
                };
            } else if (err != ESP_ERR_NOT_FOUND && err != ESP_ERR_TIMEOUT) {
                *out_err = err;
                return false;
            }
        }
        if (cfg->slot != MOSAICO_MODULE_MGR_SLOT_AUTO) {
            break;
        }
    }
    *out_err = ESP_ERR_NOT_FOUND;
    return false;
}

static int lua_modules_claim(lua_State *L)
{
    mosaico_module_mgr_slot_t slot = MOSAICO_MODULE_MGR_SLOT_AUTO;
    bool has_slot_arg = false;
    int opts_idx = 0;
    if (lua_type(L, 1) == LUA_TSTRING) {
        slot = parse_claim_slot(L, 1, 1);
        has_slot_arg = true;
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            opts_idx = 2;
        }
    } else {
        luaL_checktype(L, 1, LUA_TTABLE);
        opts_idx = 1;
    }

    const int err_arg_idx = opts_idx > 0 ? opts_idx : 1;
    uint8_t expected_type = 0;
    bool has_type = false;
    uint16_t board_id = 0;
    bool has_board_id = false;
    uint32_t timeout_ms = 0;
    bool allow_invalid = false;
    bool use_ctrl_gpio = false;
    bool probe_claimed = false;

    if (opts_idx > 0) {
        lua_pushnil(L);
        while (lua_next(L, opts_idx)) {
            luaL_argcheck(L, lua_type(L, -2) == LUA_TSTRING, opts_idx, "claim option keys must be strings");
            const char *key = lua_tostring(L, -2);
            luaL_argcheck(L, is_allowed_claim_key(key), opts_idx, "unknown claim option");
            lua_pop(L, 1);
        }

        lua_getfield(L, opts_idx, "slot");
        if (!lua_isnil(L, -1)) {
            luaL_argcheck(L, !has_slot_arg, opts_idx, "slot passed both positionally and in options");
            slot = parse_claim_slot(L, lua_gettop(L), opts_idx);
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "type");
        if (!lua_isnil(L, -1)) {
            expected_type = parse_board_type(L, lua_gettop(L), opts_idx);
            has_type = true;
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "board_id");
        if (!lua_isnil(L, -1)) {
            luaL_argcheck(L, lua_isinteger(L, -1), opts_idx, "board_id must be an integer");
            const lua_Integer bid = lua_tointeger(L, -1);
            luaL_argcheck(L, bid >= 0 && bid <= UINT16_MAX, opts_idx, "board_id must be 0..65535");
            board_id = (uint16_t)bid;
            has_board_id = true;
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "timeout_ms");
        if (!lua_isnil(L, -1)) {
            luaL_argcheck(L, lua_isinteger(L, -1), opts_idx, "timeout_ms must be an integer");
            const lua_Integer tmo = lua_tointeger(L, -1);
            luaL_argcheck(L, tmo >= 0 && tmo <= (lua_Integer)CLAIM_TIMEOUT_MAX_MS, opts_idx, "timeout_ms must be 0..60000");
            timeout_ms = (uint32_t)tmo;
        }
        lua_pop(L, 1);

        allow_invalid = opt_claim_bool(L, opts_idx, "allow_invalid_descriptor");
        use_ctrl_gpio = opt_claim_bool(L, opts_idx, "use_slot_control_gpio");
        probe_claimed = opt_claim_bool(L, opts_idx, "probe_while_claimed");
    }

    luaL_argcheck(L, !probe_claimed || use_ctrl_gpio, err_arg_idx, "probe_while_claimed requires use_slot_control_gpio");
    luaL_argcheck(L, !allow_invalid || slot != MOSAICO_MODULE_MGR_SLOT_AUTO, err_arg_idx,
                  "allow_invalid_descriptor requires an explicit left or right slot");
    luaL_argcheck(L, allow_invalid || has_type, err_arg_idx, "type is required unless allow_invalid_descriptor is true");
    luaL_argcheck(L, !(allow_invalid && has_board_id), err_arg_idx,
                  "board_id cannot be combined with allow_invalid_descriptor");

    esp_err_t err = ensure_manager();
    if (err != ESP_OK) {
        return push_module_error(L, err);
    }

    /* Pre-allocate lease userdata before claiming hardware so LUA_ERRMEM cannot leak an unguarded slot lease. */
    lease_userdata_t *ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    memset(ud, 0, sizeof(*ud));
    luaL_getmetatable(L, LEASE_METATABLE);
    lua_setmetatable(L, -2);

    mosaico_module_mgr_claim_config_t cfg = {
        .expected_type = (mosaico_board_type_t)expected_type,
        .slot = slot,
        .timeout_ms = 0,
        .flags = (allow_invalid ? MOSAICO_MODULE_CLAIM_ALLOW_INVALID_DESCRIPTOR : 0U) |
        (use_ctrl_gpio ? MOSAICO_MODULE_CLAIM_USE_SLOT_CONTROL_GPIO : 0U) |
        (probe_claimed ? MOSAICO_MODULE_CLAIM_PROBE_WHILE_CLAIMED : 0U),
    };

    mosaico_module_lease_t lease = {0};
    const int64_t deadline_us = (timeout_ms > 0) ? (esp_timer_get_time() + (int64_t)timeout_ms * 1000LL) : 0;
    bool cancelled = false;

    for (;;) {
        if (claw_lua_runtime_stop_requested(L)) {
            cancelled = true;
            break;
        }
        uint32_t bounded_rem = 0;
        if (timeout_ms > 0) {
            const int64_t rem_us = deadline_us - esp_timer_get_time();
            if (rem_us <= 0) {
                err = ESP_ERR_TIMEOUT;
                break;
            }
            const uint32_t rem_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
            bounded_rem = claw_lua_runtime_remaining_ms(L, rem_ms);
            if (bounded_rem == 0) {
                cancelled = true;
                break;
            }
        }

        if (!has_board_id) {
            const uint32_t slice_ms = (timeout_ms == 0) ? 0 : (bounded_rem < CLAIM_SLICE_MS ? bounded_rem : CLAIM_SLICE_MS);
            const bool subtick_tail = (slice_ms > 0 && pdMS_TO_TICKS(slice_ms) == 0);
            cfg.timeout_ms = subtick_tail ? 0 : slice_ms;
            err = mosaico_module_mgr_claim(&cfg, &lease);
            if (err == ESP_OK) {
                break;
            }
            if (timeout_ms == 0) {
                break;
            }
            if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_NOT_FOUND) {
                if (subtick_tail) {
                    if (claw_lua_wait_any_try(L, NULL, 0, slice_ms, NULL) == CLAW_LUA_WAIT_STOPPED) {
                        cancelled = true;
                        break;
                    }
                }
                continue;
            }
            break;
        }

        if (claim_slot_by_board_id(&cfg, board_id, &lease, &err)) {
            break;
        }
        if (err != ESP_ERR_NOT_FOUND || timeout_ms == 0) {
            break;
        }
        const uint32_t delay_ms = bounded_rem < CLAIM_POLL_MS ? bounded_rem : CLAIM_POLL_MS;
        if (claw_lua_wait_any_try(L, NULL, 0, delay_ms, NULL) == CLAW_LUA_WAIT_STOPPED) {
            cancelled = true;
            break;
        }
    }

    if (cancelled) {
        lua_pop(L, 1);
        return claw_lua_module_error(L, "cancelled", "Lua job was stopped");
    }
    if (err != ESP_OK) {
        lua_pop(L, 1);
        return push_module_error(L, err);
    }

    /* Enable the v1.0 CODEC_3V3 expansion rail (no-op on v1.2); keep enabled on release because v1.0 audio shares it. */
    err = bsp_power_set_codec_3v3(true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Enable v1.0 expansion power rail failed: %s", esp_err_to_name(err));
        (void)mosaico_module_mgr_release(&lease);
        lua_pop(L, 1);
        return push_module_error(L, err);
    }

    ud->lease = lease;
    ud->active = true;
    claw_lua_guard_attach(L, &ud->guard, LEASE_METATABLE, lease_guard_release);
    return 1;
}

static void register_lease_metatable(lua_State *L)
{
    if (luaL_newmetatable(L, LEASE_METATABLE)) {
        lua_pushcfunction(L, lua_lease_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, lua_lease_release);
        lua_setfield(L, -2, "__close");
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        lua_newtable(L);
        lua_pushcfunction(L, lua_lease_release);
        lua_setfield(L, -2, "release");
        lua_pushcfunction(L, lua_lease_release);
        lua_setfield(L, -2, "close");
        lua_pushcfunction(L, lua_lease_info);
        lua_setfield(L, -2, "info");
        lua_pushcfunction(L, lua_lease_map_gpio);
        lua_setfield(L, -2, "map_gpio");
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
}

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
        {"claim", lua_modules_claim},
        {"map_gpio", lua_modules_map_gpio},
        {NULL, NULL},
    };
    register_watcher_metatable(L);
    register_lease_metatable(L);
    luaL_newlib(L, functions);
    return 1;
}

esp_err_t lua_module_mosaico_modules_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "mosaico_modules", luaopen_mosaico_modules, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_mosaico_modules_desc, "mosaico_modules", lua_module_mosaico_modules_register);
