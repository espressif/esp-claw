/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_module_button.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "button_core.h"
#include "backends/claw_button_backend.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include "sdkconfig.h"

#define BTN_HANDLE_MT  "button.handle"
#define BTN_GROUP_MT   "button.group"
#define BTN_WATCHER_MT "button.watcher"

typedef struct {
    btn_device_t *dev;
    btn_group_t *group;
} btn_handle_ud_t;

typedef struct {
    btn_watcher_t *watcher;
} btn_watcher_ud_t;

static int push_err(lua_State *L, const char *code, const char *msg, const char *field)
{
    lua_pushnil(L);
    lua_newtable(L);
    lua_pushstring(L, code);
    lua_setfield(L, -2, "code");
    lua_pushstring(L, msg);
    lua_setfield(L, -2, "message");
    if (field) {
        lua_pushstring(L, field);
        lua_setfield(L, -2, "field");
    }
    return 2;
}

static btn_handle_ud_t *check_btn_ud(lua_State *L, int idx, bool require_open)
{
    btn_handle_ud_t *ud = luaL_checkudata(L, idx, BTN_HANDLE_MT);
    if (require_open && (!ud->dev || !ud->group || ud->group->closed)) {
        luaL_error(L, "invalid or closed button handle");
        return NULL;
    }
    return ud;
}

static btn_watcher_ud_t *check_watcher_ud(lua_State *L, int idx)
{
    return luaL_checkudata(L, idx, BTN_WATCHER_MT);
}

static void push_event_table(lua_State *L, const claw_button_event_t *ev)
{
    lua_newtable(L);
    lua_pushstring(L, ev->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, ev->name);
    lua_setfield(L, -2, "name");
    lua_pushstring(L, btn_event_to_str(ev->event));
    lua_setfield(L, -2, "event");
    lua_pushinteger(L, (lua_Integer)ev->seq);
    lua_setfield(L, -2, "seq");
    lua_pushinteger(L, (lua_Integer)ev->repeat_count);
    lua_setfield(L, -2, "repeat_count");
    lua_pushinteger(L, (lua_Integer)ev->pressed_time_ms);
    lua_setfield(L, -2, "pressed_time_ms");
    lua_pushinteger(L, (lua_Integer)ev->hold_count);
    lua_setfield(L, -2, "hold_count");
    lua_pushinteger(L, (lua_Integer)ev->timestamp_ms);
    lua_setfield(L, -2, "timestamp_ms");
    if (ev->threshold_ms > 0) {
        lua_pushinteger(L, (lua_Integer)ev->threshold_ms);
        lua_setfield(L, -2, "threshold_ms");
    }
    if (ev->clicks > 0) {
        lua_pushinteger(L, (lua_Integer)ev->clicks);
        lua_setfield(L, -2, "clicks");
    }
}

static uint32_t parse_event_mask(lua_State *L, int tbl_idx, const char *field_name, uint32_t default_mask)
{
    lua_getfield(L, tbl_idx, field_name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return default_mask;
    }

    uint32_t mask = 0;
    if (lua_type(L, -1) == LUA_TSTRING) {
        const char *name = lua_tostring(L, -1);
        button_event_t ev = btn_event_from_str(name);
        if (ev == BUTTON_EVENT_MAX) {
            lua_pop(L, 1);
            luaL_error(L, "unknown button event '%s'", name);
            return 0;
        }
        mask |= (1U << (unsigned)ev);
        lua_pop(L, 1);
        return mask;
    }

    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        luaL_error(L, "%s must be a string or array of event names", field_name);
        return 0;
    }

    lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
    if (len <= 0) {
        lua_pop(L, 1);
        luaL_error(L, "%s array must not be empty", field_name);
        return 0;
    }
    for (lua_Integer i = 1; i <= len; i++) {
        lua_rawgeti(L, -1, i);
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 2);
            luaL_error(L, "%s[%d] must be a string", field_name, (int)i);
            return 0;
        }
        const char *name = lua_tostring(L, -1);
        button_event_t ev = btn_event_from_str(name);
        if (ev == BUTTON_EVENT_MAX) {
            lua_pop(L, 2);
            luaL_error(L, "unknown button event '%s'", name);
            return 0;
        }
        mask |= (1U << (unsigned)ev);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return mask;
}

static void parse_timing_tiers(lua_State *L, int tbl_idx, uint16_t *tiers, size_t *out_count)
{
    lua_getfield(L, tbl_idx, "long_press_ms");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        *out_count = 0;
        return;
    }
    if (lua_isinteger(L, -1)) {
        lua_Integer val = lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (val <= 0 || val > UINT16_MAX) {
            luaL_error(L, "long_press_ms must be between 1 and 65535");
            return;
        }
        tiers[0] = (uint16_t)val;
        *out_count = 1;
        return;
    }
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        luaL_error(L, "long_press_ms must be an integer or array of integers");
        return;
    }

    lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
    if (len <= 0 || len > CLAW_BUTTON_MAX_TIERS) {
        lua_pop(L, 1);
        luaL_error(L, "long_press_ms array must have 1..%d entries", CLAW_BUTTON_MAX_TIERS);
        return;
    }
    uint16_t prev = 0;
    for (lua_Integer i = 1; i <= len; i++) {
        lua_rawgeti(L, -1, i);
        if (!lua_isinteger(L, -1)) {
            lua_pop(L, 2);
            luaL_error(L, "long_press_ms[%d] must be an integer", (int)i);
            return;
        }
        lua_Integer val = lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (val <= 0 || val > UINT16_MAX || (uint16_t)val <= prev) {
            lua_pop(L, 1);
            luaL_error(L, "long_press_ms entries must be strictly ascending (1..65535)");
            return;
        }
        tiers[i - 1] = (uint16_t)val;
        prev = (uint16_t)val;
    }
    lua_pop(L, 1);
    *out_count = (size_t)len;
}

static void parse_multi_clicks(lua_State *L, int tbl_idx, uint16_t *clicks, size_t *out_count)
{
    lua_getfield(L, tbl_idx, "multi_clicks");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        *out_count = 0;
        return;
    }
    if (lua_isinteger(L, -1)) {
        lua_Integer val = lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (val < 1 || val > UINT16_MAX) {
            luaL_error(L, "multi_clicks must be between 1 and 65535");
            return;
        }
        clicks[0] = (uint16_t)val;
        *out_count = 1;
        return;
    }
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        luaL_error(L, "multi_clicks must be an integer or array of integers");
        return;
    }

    lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
    if (len <= 0 || len > CLAW_BUTTON_MAX_CLICKS) {
        lua_pop(L, 1);
        luaL_error(L, "multi_clicks array must have 1..%d entries", CLAW_BUTTON_MAX_CLICKS);
        return;
    }
    for (lua_Integer i = 1; i <= len; i++) {
        lua_rawgeti(L, -1, i);
        if (!lua_isinteger(L, -1)) {
            lua_pop(L, 2);
            luaL_error(L, "multi_clicks[%d] must be an integer", (int)i);
            return;
        }
        lua_Integer val = lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (val < 1 || val > UINT16_MAX) {
            lua_pop(L, 1);
            luaL_error(L, "multi_clicks entries must be between 1 and 65535");
            return;
        }
        clicks[i - 1] = (uint16_t)val;
    }
    lua_pop(L, 1);
    *out_count = (size_t)len;
}

static bool key_in_list(const char *key, const char *const *allowed)
{
    for (size_t i = 0; allowed[i] != NULL; i++) {
        if (strcmp(key, allowed[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void check_allowed_keys(lua_State *L, int tbl_idx, const char *const *allowed, const char *ctx_name)
{
    lua_pushnil(L);
    while (lua_next(L, tbl_idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            luaL_error(L, "%s: config keys must be strings", ctx_name);
            return;
        }
        const char *k = lua_tostring(L, -2);
        if (!key_in_list(k, allowed)) {
            lua_pop(L, 2);
            luaL_error(L, "%s: unsupported config field '%s'", ctx_name, k);
            return;
        }
        lua_pop(L, 1);
    }
}

static const char *opt_str_field(lua_State *L, int idx, const char *field)
{
    lua_getfield(L, idx, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }
    if (lua_type(L, -1) != LUA_TSTRING) {
        lua_pop(L, 1);
        luaL_error(L, "%s must be a string", field);
        return NULL;
    }
    const char *val = lua_tostring(L, -1);
    lua_pop(L, 1);
    return val;
}

static bool opt_bool_field(lua_State *L, int idx, const char *field, bool fallback)
{
    lua_getfield(L, idx, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    if (!lua_isboolean(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "%s must be a boolean", field);
        return fallback;
    }
    bool val = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return val;
}

static lua_Integer opt_int_field(lua_State *L, int idx, const char *field, lua_Integer fallback,
                                 lua_Integer min_val, lua_Integer max_val)
{
    lua_getfield(L, idx, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    if (!lua_isinteger(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "%s must be an integer", field);
        return fallback;
    }
    lua_Integer val = lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (val < min_val || val > max_val) {
        luaL_error(L, "%s out of range", field);
        return fallback;
    }
    return val;
}

static lua_Integer req_int_field(lua_State *L, int idx, const char *field,
                                 lua_Integer min_val, lua_Integer max_val)
{
    lua_getfield(L, idx, field);
    if (!lua_isinteger(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "%s is required and must be an integer", field);
        return 0;
    }
    lua_Integer val = lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (val < min_val || val > max_val) {
        luaL_error(L, "%s out of range", field);
        return 0;
    }
    return val;
}

static void push_btn_handle(lua_State *L, btn_device_t *dev, btn_group_t *group)
{
    btn_handle_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    ud->dev = dev;
    ud->group = group;
    group->ref_count++;
    luaL_getmetatable(L, BTN_HANDLE_MT);
    lua_setmetatable(L, -2);
}

static void push_group_result(lua_State *L, btn_group_t *group)
{
    if (group->count == 1) {
        push_btn_handle(L, &group->devices[0], group);
        return;
    }

    lua_newtable(L);
    for (size_t i = 0; i < group->count; i++) {
        push_btn_handle(L, &group->devices[i], group);
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, (lua_Integer)(i + 1U));
        lua_setfield(L, -2, group->devices[i].name);
    }
    luaL_getmetatable(L, BTN_GROUP_MT);
    lua_setmetatable(L, -2);
}

static void parse_open_spec(lua_State *L, int idx, btn_open_spec_t *spec)
{
    memset(spec, 0, sizeof(*spec));

    const char *device_name = opt_str_field(L, idx, "device");
    const char *type_name = opt_str_field(L, idx, "type");
    if (device_name && type_name) {
        luaL_error(L, "button.open: cannot mix 'device' and 'type'");
        return;
    }

    if (device_name) {
        static const char *const k_board_keys[] = {
            "device", "long_press_ms", "short_press_ms", "multi_clicks", NULL,
        };
        check_allowed_keys(L, idx, k_board_keys, "button.open");
        if (!device_name[0] || strlen(device_name) >= CLAW_BUTTON_ID_SIZE) {
            luaL_error(L, "button.open: invalid device name");
            return;
        }
        spec->kind = CLAW_BUTTON_KIND_BOARD;
        snprintf(spec->u.board.device_name, sizeof(spec->u.board.device_name), "%s", device_name);
    } else if (type_name) {
        if (strcmp(type_name, "gpio") == 0) {
            static const char *const k_gpio_keys[] = {
                "type", "name", "gpio", "active_level", "pull", "power_save", "hys_filter",
                "long_press_ms", "short_press_ms", "multi_clicks", NULL,
            };
            check_allowed_keys(L, idx, k_gpio_keys, "button.open");
            spec->kind = CLAW_BUTTON_KIND_GPIO;
            spec->u.gpio.gpio_num = (int)req_int_field(L, idx, "gpio", 0, 255);
            spec->u.gpio.active_level = (uint8_t)opt_int_field(L, idx, "active_level", 0, 0, 1);
            const char *pull = opt_str_field(L, idx, "pull");
            if (pull) {
                if (strcmp(pull, "auto") == 0) {
                    spec->u.gpio.disable_pull = false;
                } else if (strcmp(pull, "none") == 0) {
                    spec->u.gpio.disable_pull = true;
                } else {
                    luaL_error(L, "button.open: pull must be 'auto' or 'none'");
                    return;
                }
            }
            spec->u.gpio.enable_power_save = opt_bool_field(L, idx, "power_save", false);
            spec->u.gpio.hys_filter = opt_bool_field(L, idx, "hys_filter", false);
        } else if (strcmp(type_name, "adc") == 0) {
            static const char *const k_adc_keys[] = {
                "type", "name", "unit", "channel", "buttons",
                "long_press_ms", "short_press_ms", "multi_clicks", NULL,
            };
            static const char *const k_adc_item_keys[] = {
                "name", "min_mv", "max_mv", NULL,
            };
            check_allowed_keys(L, idx, k_adc_keys, "button.open");
            spec->kind = CLAW_BUTTON_KIND_ADC;
            spec->u.adc.unit = (int)req_int_field(L, idx, "unit", 1, 2);
            spec->u.adc.channel = (int)req_int_field(L, idx, "channel", 0, 15);
            lua_getfield(L, idx, "buttons");
            if (lua_type(L, -1) != LUA_TTABLE) {
                lua_pop(L, 1);
                luaL_error(L, "button.open: adc requires buttons array");
                return;
            }
            lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
            if (len <= 0 || len > CLAW_BUTTON_ADC_MAX_PER_CHAN) {
                lua_pop(L, 1);
                luaL_error(L, "button.open: adc buttons array must have 1..%d items",
                           CLAW_BUTTON_ADC_MAX_PER_CHAN);
                return;
            }
            spec->u.adc.count = (size_t)len;
            for (lua_Integer i = 1; i <= len; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_type(L, -1) != LUA_TTABLE) {
                    lua_pop(L, 2);
                    luaL_error(L, "button.open: buttons[%d] must be a table", (int)i);
                    return;
                }
                int item_idx = lua_gettop(L);
                check_allowed_keys(L, item_idx, k_adc_item_keys, "button.open.buttons");
                const char *bname = opt_str_field(L, item_idx, "name");
                if (!bname || !bname[0] || strcmp(bname, "close") == 0 ||
                        strlen(bname) >= CLAW_BUTTON_NAME_SIZE) {
                    lua_pop(L, 2);
                    luaL_error(L, "button.open: buttons[%d].name is invalid", (int)i);
                    return;
                }
                lua_Integer min_mv = req_int_field(L, item_idx, "min_mv", 0, 5000);
                lua_Integer max_mv = req_int_field(L, item_idx, "max_mv", 1, 5000);
                if (min_mv > max_mv) {
                    lua_pop(L, 2);
                    luaL_error(L, "button.open: buttons[%d] min_mv > max_mv", (int)i);
                    return;
                }
                snprintf(spec->u.adc.items[i - 1].name, sizeof(spec->u.adc.items[i - 1].name), "%s", bname);
                spec->u.adc.items[i - 1].min_mv = (uint16_t)min_mv;
                spec->u.adc.items[i - 1].max_mv = (uint16_t)max_mv;
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        } else if (strcmp(type_name, "matrix") == 0) {
            static const char *const k_matrix_keys[] = {
                "type", "name", "rows", "cols", "labels",
                "long_press_ms", "short_press_ms", "multi_clicks", NULL,
            };
            check_allowed_keys(L, idx, k_matrix_keys, "button.open");
            spec->kind = CLAW_BUTTON_KIND_MATRIX;

            lua_getfield(L, idx, "rows");
            lua_getfield(L, idx, "cols");
            if (lua_type(L, -2) != LUA_TTABLE || lua_type(L, -1) != LUA_TTABLE) {
                lua_pop(L, 2);
                luaL_error(L, "button.open: matrix requires rows and cols integer arrays");
                return;
            }
            lua_Integer row_count = (lua_Integer)lua_rawlen(L, -2);
            lua_Integer col_count = (lua_Integer)lua_rawlen(L, -1);
            if (row_count <= 0 || col_count <= 0 || row_count > 16 || col_count > 16 ||
                    (size_t)(row_count * col_count) > CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM) {
                lua_pop(L, 2);
                luaL_error(L, "button.open: invalid matrix dimensions");
                return;
            }

            /* Validate element types before allocating heap memory so luaL_error cannot leak. */
            int rows_idx = lua_gettop(L) - 1;
            int cols_idx = lua_gettop(L);
            for (lua_Integer i = 1; i <= row_count; i++) {
                lua_rawgeti(L, rows_idx, i);
                if (!lua_isinteger(L, -1) || lua_tointeger(L, -1) < 0) {
                    lua_pop(L, 3);
                    luaL_error(L, "button.open: rows[%d] must be a non-negative integer", (int)i);
                    return;
                }
                lua_pop(L, 1);
            }
            for (lua_Integer i = 1; i <= col_count; i++) {
                lua_rawgeti(L, cols_idx, i);
                if (!lua_isinteger(L, -1) || lua_tointeger(L, -1) < 0) {
                    lua_pop(L, 3);
                    luaL_error(L, "button.open: cols[%d] must be a non-negative integer", (int)i);
                    return;
                }
                lua_pop(L, 1);
            }

            lua_getfield(L, idx, "labels");
            bool has_labels = !lua_isnil(L, -1);
            if (has_labels) {
                if (lua_type(L, -1) != LUA_TTABLE || (lua_Integer)lua_rawlen(L, -1) != row_count * col_count) {
                    lua_pop(L, 3);
                    luaL_error(L, "button.open: labels must match rows * cols");
                    return;
                }
                int lbl_idx = lua_gettop(L);
                for (lua_Integer i = 1; i <= row_count * col_count; i++) {
                    lua_rawgeti(L, lbl_idx, i);
                    const char *lbl = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
                    if (!lbl || !lbl[0] || strcmp(lbl, "close") == 0 ||
                            strlen(lbl) >= CLAW_BUTTON_NAME_SIZE) {
                        lua_pop(L, 4);
                        luaL_error(L, "button.open: labels[%d] is invalid", (int)i);
                        return;
                    }
                    lua_pop(L, 1);
                }
            }

            spec->u.matrix.row_count = (size_t)row_count;
            spec->u.matrix.col_count = (size_t)col_count;
            spec->u.matrix.rows = calloc((size_t)row_count, sizeof(int32_t));
            spec->u.matrix.cols = calloc((size_t)col_count, sizeof(int32_t));
            if (has_labels) {
                spec->u.matrix.label_count = (size_t)(row_count * col_count);
                spec->u.matrix.labels = calloc(spec->u.matrix.label_count, sizeof(char *));
            }
            if (!spec->u.matrix.rows || !spec->u.matrix.cols || (has_labels && !spec->u.matrix.labels)) {
                lua_pop(L, 3);
                btn_spec_cleanup(spec);
                luaL_error(L, "button.open: out of memory");
                return;
            }

            for (lua_Integer i = 1; i <= row_count; i++) {
                lua_rawgeti(L, rows_idx, i);
                spec->u.matrix.rows[i - 1] = (int32_t)lua_tointeger(L, -1);
                lua_pop(L, 1);
            }
            for (lua_Integer i = 1; i <= col_count; i++) {
                lua_rawgeti(L, cols_idx, i);
                spec->u.matrix.cols[i - 1] = (int32_t)lua_tointeger(L, -1);
                lua_pop(L, 1);
            }
            if (has_labels) {
                int lbl_idx = lua_gettop(L);
                for (lua_Integer i = 1; i <= row_count * col_count; i++) {
                    lua_rawgeti(L, lbl_idx, i);
                    const char *lbl = lua_tostring(L, -1);
                    spec->u.matrix.labels[i - 1] = strdup(lbl);
                    lua_pop(L, 1);
                    if (!spec->u.matrix.labels[i - 1]) {
                        lua_pop(L, 3);
                        btn_spec_cleanup(spec);
                        luaL_error(L, "button.open: out of memory");
                        return;
                    }
                }
            }
            lua_pop(L, 3);
        } else if (strcmp(type_name, "mock") == 0) {
            static const char *const k_mock_keys[] = {
                "type", "name", "active", "long_press_ms", "short_press_ms", "multi_clicks", NULL,
            };
            check_allowed_keys(L, idx, k_mock_keys, "button.open");
            spec->kind = CLAW_BUTTON_KIND_MOCK;
            spec->u.mock.initial_active = opt_bool_field(L, idx, "active", false) ? 1U : 0U;
        } else {
            luaL_error(L, "button.open: unsupported type '%s'", type_name);
            return;
        }
    } else {
        luaL_error(L, "button.open: either 'device' or 'type' is required");
        return;
    }

    const char *custom_name = opt_str_field(L, idx, "name");
    if (custom_name) {
        if (!custom_name[0] || strlen(custom_name) >= CLAW_BUTTON_NAME_SIZE) {
            btn_spec_cleanup(spec);
            luaL_error(L, "button.open: invalid name");
            return;
        }
        snprintf(spec->name, sizeof(spec->name), "%s", custom_name);
    }

    spec->short_press_ms = (uint16_t)opt_int_field(L, idx, "short_press_ms", 0, 1, UINT16_MAX);
    parse_timing_tiers(L, idx, spec->long_press_ms, &spec->long_press_count);
    parse_multi_clicks(L, idx, spec->multi_clicks, &spec->multi_click_count);
    if (spec->long_press_count > 0) {
        uint16_t eff_short = spec->short_press_ms ? spec->short_press_ms : CLAW_BUTTON_DEFAULT_SHORT_MS;
        if (spec->long_press_ms[0] <= eff_short) {
            btn_spec_cleanup(spec);
            luaL_error(L, "button.open: long_press_ms must be greater than short_press_ms (%u)",
                       (unsigned)eff_short);
            return;
        }
    }
}

static esp_err_t open_from_spec(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                btn_group_t **out_group, const char **out_code, const char **out_msg)
{
    *out_code = "hardware_error";
    *out_msg = "button open failed";

    switch (spec->kind) {
    case CLAW_BUTTON_KIND_BOARD: {
        esp_err_t err = btn_backend_board_open(L, ctx, spec, out_group, out_code);
        if (err != ESP_OK) {
            *out_msg = (strcmp(*out_code, "not_found") == 0) ? "board button not found"
                       : (strcmp(*out_code, "busy") == 0) ? "board button is busy"
                       : "failed to open board button";
        }
        return err;
    }
    case CLAW_BUTTON_KIND_GPIO: {
#ifdef CONFIG_IDF_TARGET_LINUX
        *out_code = "unavailable";
        *out_msg = "gpio backend unavailable on linux";
        return ESP_ERR_NOT_SUPPORTED;
#else
        esp_err_t err = btn_backend_gpio_open(L, ctx, spec, out_group, out_code);
        if (err != ESP_OK) {
            *out_msg = (strcmp(*out_code, "busy") == 0) ? "gpio resource is busy"
                       : "failed to open gpio button";
        }
        return err;
#endif
    }
    case CLAW_BUTTON_KIND_ADC: {
#if !defined(CONFIG_IDF_TARGET_LINUX) && CONFIG_LUA_MODULE_BUTTON_BACKEND_ADC
        esp_err_t err = btn_backend_adc_open(L, ctx, spec, out_group, out_code);
        if (err != ESP_OK) {
            *out_msg = (strcmp(*out_code, "busy") == 0) ? "adc resource is busy"
                       : "failed to open adc button";
        }
        return err;
#else
        *out_code = "unavailable";
        *out_msg = "adc button backend is disabled";
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    case CLAW_BUTTON_KIND_MATRIX: {
#if !defined(CONFIG_IDF_TARGET_LINUX) && CONFIG_LUA_MODULE_BUTTON_BACKEND_MATRIX
        esp_err_t err = btn_backend_matrix_open(L, ctx, spec, out_group, out_code);
        if (err != ESP_OK) {
            *out_msg = (strcmp(*out_code, "busy") == 0) ? "matrix gpio resource is busy"
                       : "failed to open matrix buttons";
        }
        return err;
#else
        *out_code = "unavailable";
        *out_msg = "matrix button backend is disabled";
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    case CLAW_BUTTON_KIND_MOCK: {
#if CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK
        esp_err_t err = btn_backend_mock_open(L, ctx, spec, out_group, out_code);
        if (err != ESP_OK) {
            *out_msg = "failed to open mock button";
        }
        return err;
#else
        *out_code = "unavailable";
        *out_msg = "mock button backend is disabled";
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    default:
        *out_code = "invalid_argument";
        *out_msg = "unsupported button kind";
        return ESP_ERR_INVALID_ARG;
    }
}

static void push_device_info_table(lua_State *L, btn_device_t *dev, bool include_pressed)
{
    lua_newtable(L);
    lua_pushstring(L, dev->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, dev->name);
    lua_setfield(L, -2, "name");
    lua_pushstring(L, btn_kind_to_str(dev->group->kind));
    lua_setfield(L, -2, "kind");
    if (dev->group_name[0]) {
        lua_pushstring(L, dev->group_name);
        lua_setfield(L, -2, "group");
    }
    if (dev->has_active_level) {
        lua_pushinteger(L, dev->active_level);
        lua_setfield(L, -2, "active_level");
    }
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "opened");
    lua_pushinteger(L, dev->short_press_ms);
    lua_setfield(L, -2, "short_press_ms");

    if (dev->long_press_count > 1) {
        lua_newtable(L);
        for (size_t i = 0; i < dev->long_press_count; i++) {
            lua_pushinteger(L, dev->long_press_ms[i]);
            lua_rawseti(L, -2, (lua_Integer)(i + 1U));
        }
        lua_setfield(L, -2, "long_press_ms");
    } else {
        uint16_t lms = dev->long_press_count == 1 ? dev->long_press_ms[0] : CLAW_BUTTON_DEFAULT_LONG_MS;
        lua_pushinteger(L, lms);
        lua_setfield(L, -2, "long_press_ms");
    }

    if (include_pressed) {
        bool pressed = false;
        if (btn_device_read_pressed(dev, &pressed) == ESP_OK) {
            lua_pushboolean(L, pressed ? 1 : 0);
            lua_setfield(L, -2, "pressed");
        }
    }
}

static void push_board_desc_table(lua_State *L, const btn_board_desc_t *desc)
{
    lua_newtable(L);
    lua_pushstring(L, desc->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, desc->name);
    lua_setfield(L, -2, "name");
    lua_pushstring(L, "board");
    lua_setfield(L, -2, "kind");
    lua_pushstring(L, desc->sub_type);
    lua_setfield(L, -2, "sub_type");
    if (desc->group[0]) {
        lua_pushstring(L, desc->group);
        lua_setfield(L, -2, "group");
    }
    if (desc->has_active_level) {
        lua_pushinteger(L, desc->active_level);
        lua_setfield(L, -2, "active_level");
    }
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "opened");
}

static int lua_btn_list(lua_State *L)
{
    btn_context_t *ctx = btn_context_ensure(L);
    btn_board_desc_t board_items[CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM];
    size_t board_count = btn_backend_board_list(board_items, CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM);

    lua_newtable(L);
    lua_Integer out_idx = 1;

    for (size_t i = 0; i < board_count; i++) {
        btn_device_t *open_dev = btn_context_find_device(ctx, board_items[i].id);
        if (open_dev) {
            push_device_info_table(L, open_dev, true);
        } else {
            push_board_desc_table(L, &board_items[i]);
        }
        lua_rawseti(L, -2, out_idx++);
    }

    /* Append open non-board handles (or any open handles not listed in board_items). */
    btn_device_t *open_devs[CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM];
    size_t open_count = btn_context_collect_open(ctx, open_devs, CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM);
    for (size_t i = 0; i < open_count; i++) {
        bool already_emitted = false;
        for (size_t j = 0; j < board_count; j++) {
            if (strcmp(open_devs[i]->id, board_items[j].id) == 0) {
                already_emitted = true;
                break;
            }
        }
        if (!already_emitted) {
            push_device_info_table(L, open_devs[i], true);
            lua_rawseti(L, -2, out_idx++);
        }
    }

    return 1;
}

static int lua_btn_open(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_argcheck(L, lua_gettop(L) == 1, 1, "expected one config table");

    btn_context_t *ctx = btn_context_ensure(L);
    btn_open_spec_t spec;
    parse_open_spec(L, 1, &spec);

    btn_group_t *group = NULL;
    const char *err_code = NULL;
    const char *err_msg = NULL;
    esp_err_t err = open_from_spec(L, ctx, &spec, &group, &err_code, &err_msg);
    btn_spec_cleanup(&spec);

    if (err != ESP_OK || !group) {
        return push_err(L, err_code ? err_code : "hardware_error",
                        err_msg ? err_msg : esp_err_to_name(err), NULL);
    }

    push_group_result(L, group);
    return 1;
}

static int lua_btn_handle_info(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    push_device_info_table(L, ud->dev, false);
    return 1;
}

static int lua_btn_handle_is_pressed(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    bool pressed = false;
    esp_err_t err = btn_device_read_pressed(ud->dev, &pressed);
    if (err != ESP_OK) {
        return push_err(L, "hardware_error", esp_err_to_name(err), NULL);
    }
    lua_pushboolean(L, pressed ? 1 : 0);
    return 1;
}

static int lua_btn_handle_set_timing(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    luaL_checktype(L, 2, LUA_TTABLE);

    static const char *const k_timing_keys[] = {
        "long_press_ms", "short_press_ms", NULL,
    };
    check_allowed_keys(L, 2, k_timing_keys, "btn:set_timing");

    lua_Integer lms = opt_int_field(L, 2, "long_press_ms", -1, 1, UINT16_MAX);
    lua_Integer sms = opt_int_field(L, 2, "short_press_ms", -1, 1, UINT16_MAX);
    bool has_long = (lms > 0);
    bool has_short = (sms > 0);
    if (!has_long && !has_short) {
        luaL_error(L, "btn:set_timing: provide long_press_ms and/or short_press_ms");
        return 0;
    }

    esp_err_t err = btn_device_set_timing(ud->dev,
                                          has_long ? (uint16_t)lms : 0, has_long,
                                          has_short ? (uint16_t)sms : 0, has_short);
    if (err != ESP_OK) {
        return push_err(L, "hardware_error", esp_err_to_name(err), NULL);
    }
    lua_pushboolean(L, 1);
    return 1;
}

#if CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK
static int lua_btn_handle_set_level(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    uint8_t active = 0;
    if (lua_isboolean(L, 2)) {
        active = lua_toboolean(L, 2) ? 1U : 0U;
    } else if (lua_isinteger(L, 2)) {
        lua_Integer v = lua_tointeger(L, 2);
        luaL_argcheck(L, v == 0 || v == 1, 2, "level must be 0/1 or boolean");
        active = (uint8_t)v;
    } else {
        return luaL_error(L, "level must be boolean or 0/1");
    }

    esp_err_t err = btn_backend_mock_set_level(ud->dev, active);
    if (err != ESP_OK) {
        return push_err(L, "invalid_argument", "set_level is supported only on mock buttons", NULL);
    }
    lua_pushboolean(L, 1);
    return 1;
}
#endif

static int lua_btn_handle_close(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, false);
    if (ud->group && !ud->group->closed) {
        esp_err_t err = btn_group_close(ud->group);
        if (err != ESP_OK) {
            return push_err(L, "hardware_error", esp_err_to_name(err), NULL);
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_btn_handle_gc(lua_State *L)
{
    btn_handle_ud_t *ud = luaL_testudata(L, 1, BTN_HANDLE_MT);
    if (ud && ud->group) {
        btn_group_unref(ud->group);
        ud->group = NULL;
        ud->dev = NULL;
    }
    return 0;
}

static int lua_btn_group_close(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_rawgeti(L, 1, 1);
    btn_handle_ud_t *ud = luaL_testudata(L, -1, BTN_HANDLE_MT);
    lua_pop(L, 1);
    if (ud && ud->group && !ud->group->closed) {
        esp_err_t err = btn_group_close(ud->group);
        if (err != ESP_OK) {
            return push_err(L, "hardware_error", esp_err_to_name(err), NULL);
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static void push_watcher_ud(lua_State *L, btn_watcher_t *w)
{
    btn_watcher_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    ud->watcher = w;
    luaL_getmetatable(L, BTN_WATCHER_MT);
    lua_setmetatable(L, -2);
}

static int create_watcher_common(lua_State *L, btn_context_t *ctx,
                                 btn_device_t *const *devs, size_t dev_count,
                                 uint32_t event_mask, size_t queue_size)
{
    btn_watcher_t *w = NULL;
    esp_err_t err = btn_watcher_create(L, ctx, devs, dev_count, event_mask, queue_size, &w);
    if (err != ESP_OK) {
        const char *code = (err == ESP_ERR_NO_MEM) ? "no_memory" : "invalid_argument";
        return push_err(L, code, esp_err_to_name(err), NULL);
    }
    push_watcher_ud(L, w);
    return 1;
}

static int lua_btn_handle_watch(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    btn_context_t *ctx = btn_context_ensure(L);

    uint32_t event_mask = CLAW_BUTTON_EVENT_MASK_ALL;
    size_t queue_size = CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        static const char *const k_watch_keys[] = {
            "events", "queue_size", NULL,
        };
        check_allowed_keys(L, 2, k_watch_keys, "btn:watch");
        event_mask = parse_event_mask(L, 2, "events", CLAW_BUTTON_EVENT_MASK_ALL);
        queue_size = (size_t)opt_int_field(L, 2, "queue_size",
                                           CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE,
                                           CLAW_BUTTON_MIN_QUEUE_SIZE,
                                           CLAW_BUTTON_MAX_QUEUE_SIZE);
    }

    btn_device_t *devs[1] = { ud->dev };
    return create_watcher_common(L, ctx, devs, 1, event_mask, queue_size);
}

static int lua_btn_watch(lua_State *L)
{
    btn_context_t *ctx = btn_context_ensure(L);

    uint32_t event_mask = CLAW_BUTTON_EVENT_MASK_ALL;
    size_t queue_size = CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE;
    btn_device_t *devs[CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM];
    size_t dev_count = 0;

    if (!lua_isnoneornil(L, 1)) {
        luaL_checktype(L, 1, LUA_TTABLE);
        static const char *const k_watch_keys[] = {
            "buttons", "events", "queue_size", NULL,
        };
        check_allowed_keys(L, 1, k_watch_keys, "button.watch");
        event_mask = parse_event_mask(L, 1, "events", CLAW_BUTTON_EVENT_MASK_ALL);
        queue_size = (size_t)opt_int_field(L, 1, "queue_size",
                                           CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE,
                                           CLAW_BUTTON_MIN_QUEUE_SIZE,
                                           CLAW_BUTTON_MAX_QUEUE_SIZE);

        lua_getfield(L, 1, "buttons");
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) != LUA_TTABLE) {
                lua_pop(L, 1);
                return luaL_error(L, "button.watch: buttons must be an array of button handles");
            }
            lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
            if (len <= 0 || len > CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM) {
                lua_pop(L, 1);
                return luaL_error(L, "button.watch: invalid buttons array length");
            }
            for (lua_Integer i = 1; i <= len; i++) {
                lua_rawgeti(L, -1, i);
                btn_handle_ud_t *hud = luaL_testudata(L, -1, BTN_HANDLE_MT);
                if (!hud || !hud->dev || !hud->group || hud->group->closed) {
                    lua_pop(L, 2);
                    return luaL_error(L, "button.watch: buttons[%d] must be an open button handle", (int)i);
                }
                devs[dev_count++] = hud->dev;
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    return create_watcher_common(L, ctx, devs, dev_count, event_mask, queue_size);
}

static int wait_on_watcher(lua_State *L, btn_watcher_t *w, uint32_t timeout_ms, bool has_timeout,
                           btn_group_t *temp_group)
{
    claw_button_event_t ev;
    if (btn_watcher_pop(w, &ev)) {
        if (temp_group) {
            btn_watcher_close(w);
            (void)btn_group_close(temp_group);
        }
        push_event_table(L, &ev);
        return 1;
    }

    if (has_timeout && timeout_ms == 0) {
        if (temp_group) {
            btn_watcher_close(w);
            (void)btn_group_close(temp_group);
        }
        claw_lua_runtime_check_interrupt(L);
        return push_err(L, "timeout", "no event pending", NULL);
    }

    claw_lua_wait_source_t src = btn_watcher_wait_source(w);
    int64_t deadline_us = has_timeout ? (esp_timer_get_time() + (int64_t)timeout_ms * 1000LL) : 0;

    for (;;) {
        uint32_t wait_ms = CLAW_LUA_WAIT_INFINITE;
        if (has_timeout) {
            int64_t left_us = deadline_us - esp_timer_get_time();
            if (left_us <= 0) {
                if (temp_group) {
                    btn_watcher_close(w);
                    (void)btn_group_close(temp_group);
                }
                return push_err(L, "timeout", "timed out waiting for button event", NULL);
            }
            wait_ms = (uint32_t)((left_us + 999LL) / 1000LL);
        }

        claw_lua_wait_result_t wr = claw_lua_wait_one_try(L, &src, wait_ms);
        if (wr == CLAW_LUA_WAIT_STOPPED) {
            if (temp_group) {
                btn_watcher_close(w);
                (void)btn_group_close(temp_group);
            }
            claw_lua_runtime_check_interrupt(L);
            return push_err(L, "closed", "wait interrupted", NULL);
        }
        if (btn_watcher_pop(w, &ev)) {
            if (temp_group) {
                btn_watcher_close(w);
                (void)btn_group_close(temp_group);
            }
            push_event_table(L, &ev);
            return 1;
        }
        if (btn_watcher_is_closed(w)) {
            if (temp_group) {
                btn_watcher_close(w);
                (void)btn_group_close(temp_group);
            }
            return push_err(L, "closed", "watcher is closed", NULL);
        }
        if (wr == CLAW_LUA_WAIT_TIMEOUT) {
            if (temp_group) {
                btn_watcher_close(w);
                (void)btn_group_close(temp_group);
            }
            return push_err(L, "timeout", "timed out waiting for button event", NULL);
        }
    }
}

static int lua_btn_handle_wait(lua_State *L)
{
    btn_handle_ud_t *ud = check_btn_ud(L, 1, true);
    btn_context_t *ctx = btn_context_ensure(L);

    uint32_t event_mask = CLAW_BUTTON_EVENT_MASK_DEFAULT_WAIT;
    bool has_timeout = false;
    uint32_t timeout_ms = 0;

    int timeout_arg = 2;
    if (lua_type(L, 2) == LUA_TTABLE) {
        static const char *const k_wait_keys[] = { "events", NULL };
        check_allowed_keys(L, 2, k_wait_keys, "btn:wait");
        event_mask = parse_event_mask(L, 2, "events", CLAW_BUTTON_EVENT_MASK_DEFAULT_WAIT);
        timeout_arg = 3;
    }

    if (!lua_isnoneornil(L, timeout_arg)) {
        lua_Integer t = luaL_checkinteger(L, timeout_arg);
        luaL_argcheck(L, t >= 0 && t <= INT32_MAX, timeout_arg, "timeout_ms must be >= 0");
        has_timeout = true;
        timeout_ms = (uint32_t)t;
    }

    btn_device_t *devs[1] = { ud->dev };
    btn_watcher_t *w = NULL;
    esp_err_t err = btn_watcher_create(L, ctx, devs, 1, event_mask,
                                       CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE, &w);
    if (err != ESP_OK) {
        return push_err(L, "no_memory", esp_err_to_name(err), NULL);
    }

    /* Anchor watcher as a userdata so GC frees it even if wait is interrupted by longjmp. */
    push_watcher_ud(L, w);
    int rc = wait_on_watcher(L, w, timeout_ms, has_timeout, NULL);
    btn_watcher_close(w);
    return rc;
}

static int lua_btn_wait(lua_State *L)
{
    btn_context_t *ctx = btn_context_ensure(L);
    uint32_t event_mask = CLAW_BUTTON_EVENT_MASK_DEFAULT_WAIT;
    bool has_timeout = false;
    uint32_t timeout_ms = 0;
    const char *device_name = NULL;
    btn_device_t *target_dev = NULL;

    int timeout_arg = 2;
    if (lua_isinteger(L, 1)) {
        timeout_arg = 1;
    } else if (!lua_isnoneornil(L, 1)) {
        luaL_checktype(L, 1, LUA_TTABLE);
        static const char *const k_wait_keys[] = {
            "device", "button", "events", NULL,
        };
        check_allowed_keys(L, 1, k_wait_keys, "button.wait");
        event_mask = parse_event_mask(L, 1, "events", CLAW_BUTTON_EVENT_MASK_DEFAULT_WAIT);
        device_name = opt_str_field(L, 1, "device");

        lua_getfield(L, 1, "button");
        if (!lua_isnil(L, -1)) {
            btn_handle_ud_t *hud = luaL_testudata(L, -1, BTN_HANDLE_MT);
            if (!hud || !hud->dev || !hud->group || hud->group->closed) {
                lua_pop(L, 1);
                return luaL_error(L, "button.wait: 'button' must be an open button handle");
            }
            if (device_name) {
                lua_pop(L, 1);
                return luaL_error(L, "button.wait: cannot specify both 'device' and 'button'");
            }
            target_dev = hud->dev;
        }
        lua_pop(L, 1);
    }

    if (!lua_isnoneornil(L, timeout_arg)) {
        lua_Integer t = luaL_checkinteger(L, timeout_arg);
        luaL_argcheck(L, t >= 0 && t <= INT32_MAX, timeout_arg, "timeout_ms must be >= 0");
        has_timeout = true;
        timeout_ms = (uint32_t)t;
    }

    btn_group_t *temp_group = NULL;
    if (!target_dev && device_name) {
        target_dev = btn_context_find_device(ctx, device_name);
        if (!target_dev) {
            btn_open_spec_t spec;
            memset(&spec, 0, sizeof(spec));
            spec.kind = CLAW_BUTTON_KIND_BOARD;
            snprintf(spec.u.board.device_name, sizeof(spec.u.board.device_name), "%s", device_name);
            const char *code = NULL;
            const char *msg = NULL;
            esp_err_t oerr = open_from_spec(L, ctx, &spec, &temp_group, &code, &msg);
            if (oerr != ESP_OK || !temp_group) {
                return push_err(L, code ? code : "hardware_error", msg ? msg : esp_err_to_name(oerr), NULL);
            }
            target_dev = &temp_group->devices[0];
            push_btn_handle(L, target_dev, temp_group);
        }
    } else if (!target_dev && btn_context_open_key_count(ctx) == 0) {
        btn_board_desc_t board_items[1];
        if (btn_backend_board_list(board_items, 1) == 0) {
            return push_err(L, "not_found", "no onboard or open buttons available", NULL);
        }
        btn_open_spec_t spec;
        memset(&spec, 0, sizeof(spec));
        spec.kind = CLAW_BUTTON_KIND_BOARD;
        snprintf(spec.u.board.device_name, sizeof(spec.u.board.device_name), "%s", board_items[0].id);
        const char *code = NULL;
        const char *msg = NULL;
        esp_err_t oerr = open_from_spec(L, ctx, &spec, &temp_group, &code, &msg);
        if (oerr != ESP_OK || !temp_group) {
            return push_err(L, code ? code : "hardware_error", msg ? msg : esp_err_to_name(oerr), NULL);
        }
        target_dev = &temp_group->devices[0];
        push_btn_handle(L, target_dev, temp_group);
    }

    btn_device_t *devs[1] = { target_dev };
    size_t dev_count = target_dev ? 1U : 0U;
    btn_watcher_t *w = NULL;
    esp_err_t err = btn_watcher_create(L, ctx, devs, dev_count, event_mask,
                                       CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE, &w);
    if (err != ESP_OK) {
        if (temp_group) {
            (void)btn_group_close(temp_group);
        }
        return push_err(L, "no_memory", esp_err_to_name(err), NULL);
    }

    /* Anchor watcher as a userdata so GC frees it even if wait is interrupted by longjmp. */
    push_watcher_ud(L, w);
    int rc = wait_on_watcher(L, w, timeout_ms, has_timeout, temp_group);
    btn_watcher_close(w);
    return rc;
}

static int lua_watcher_next(lua_State *L)
{
    btn_watcher_ud_t *ud = check_watcher_ud(L, 1);
    if (!ud->watcher || btn_watcher_is_closed(ud->watcher)) {
        return push_err(L, "closed", "watcher is closed", NULL);
    }

    uint32_t timeout_ms = 0;
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer t = luaL_checkinteger(L, 2);
        luaL_argcheck(L, t >= 0 && t <= INT32_MAX, 2, "timeout_ms must be >= 0");
        timeout_ms = (uint32_t)t;
    }
    return wait_on_watcher(L, ud->watcher, timeout_ms, true, NULL);
}

static int lua_watcher_drain(lua_State *L)
{
    btn_watcher_ud_t *ud = check_watcher_ud(L, 1);
    if (!ud->watcher || btn_watcher_is_closed(ud->watcher)) {
        luaL_error(L, "watcher is closed");
        return 0;
    }

    lua_newtable(L);
    lua_Integer idx = 1;
    claw_button_event_t ev;
    while (btn_watcher_pop(ud->watcher, &ev)) {
        push_event_table(L, &ev);
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

static int lua_watcher_stats(lua_State *L)
{
    btn_watcher_ud_t *ud = check_watcher_ud(L, 1);
    if (!ud->watcher) {
        luaL_error(L, "watcher is closed");
        return 0;
    }

    claw_button_watcher_stats_t st;
    btn_watcher_stats(ud->watcher, &st);
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)st.queued);
    lua_setfield(L, -2, "queued");
    lua_pushinteger(L, (lua_Integer)st.capacity);
    lua_setfield(L, -2, "capacity");
    lua_pushinteger(L, (lua_Integer)st.peak);
    lua_setfield(L, -2, "peak");
    lua_pushinteger(L, (lua_Integer)st.dropped);
    lua_setfield(L, -2, "dropped");
    return 1;
}

static int lua_watcher_close(lua_State *L)
{
    btn_watcher_ud_t *ud = check_watcher_ud(L, 1);
    if (ud->watcher) {
        btn_watcher_close(ud->watcher);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_watcher_gc(lua_State *L)
{
    btn_watcher_ud_t *ud = luaL_testudata(L, 1, BTN_WATCHER_MT);
    if (ud && ud->watcher) {
        btn_watcher_destroy(ud->watcher);
        ud->watcher = NULL;
    }
    return 0;
}

static bool watcher_wait_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    btn_watcher_ud_t *ud = luaL_testudata(L, index, BTN_WATCHER_MT);
    if (!ud || !ud->watcher) {
        return false;
    }
    *out = btn_watcher_wait_source(ud->watcher);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_watcher_wait_adapter = {
    .get_source = watcher_wait_get_source,
};

static int lua_btn_get(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    btn_context_t *ctx = btn_context_ensure(L);
    btn_device_t *open_dev = btn_context_find_device(ctx, id);
    if (open_dev) {
        push_device_info_table(L, open_dev, true);
        return 1;
    }

    btn_board_desc_t board_items[CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM];
    size_t board_count = btn_backend_board_list(board_items, CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM);
    for (size_t i = 0; i < board_count; i++) {
        if (strcmp(board_items[i].id, id) == 0) {
            push_board_desc_table(L, &board_items[i]);
            return 1;
        }
    }

    return push_err(L, "not_found", "button not found", NULL);
}

static void register_metatables(lua_State *L)
{
    if (luaL_newmetatable(L, BTN_HANDLE_MT)) {
        static const luaL_Reg handle_methods[] = {
            {"info",       lua_btn_handle_info},
            {"is_pressed", lua_btn_handle_is_pressed},
            {"wait",       lua_btn_handle_wait},
            {"watch",      lua_btn_handle_watch},
            {"set_timing", lua_btn_handle_set_timing},
            {"close",      lua_btn_handle_close},
#if CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK
            {"set_level",  lua_btn_handle_set_level},
#endif
            {NULL, NULL},
        };
        lua_newtable(L);
        luaL_setfuncs(L, handle_methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_btn_handle_close);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, lua_btn_handle_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_pop(L, 1);

    if (luaL_newmetatable(L, BTN_GROUP_MT)) {
        static const luaL_Reg group_methods[] = {
            {"close", lua_btn_group_close},
            {NULL, NULL},
        };
        lua_newtable(L);
        luaL_setfuncs(L, group_methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_btn_group_close);
        lua_setfield(L, -2, "__close");
    }
    lua_pop(L, 1);

    if (luaL_newmetatable(L, BTN_WATCHER_MT)) {
        static const luaL_Reg watcher_methods[] = {
            {"next",  lua_watcher_next},
            {"drain", lua_watcher_drain},
            {"stats", lua_watcher_stats},
            {"close", lua_watcher_close},
            {NULL, NULL},
        };
        lua_newtable(L);
        luaL_setfuncs(L, watcher_methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_watcher_close);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, lua_watcher_gc);
        lua_setfield(L, -2, "__gc");
        claw_lua_wait_register_metatable(L, -1, &s_watcher_wait_adapter);
    }
    lua_pop(L, 1);
}

int luaopen_button(lua_State *L)
{
    (void)btn_context_ensure(L);
    register_metatables(L);

    static const luaL_Reg funcs[] = {
        {"list",  lua_btn_list},
        {"get",   lua_btn_get},
        {"open",  lua_btn_open},
        {"wait",  lua_btn_wait},
        {"watch", lua_btn_watch},
        {NULL, NULL},
    };
    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    return 1;
}

esp_err_t lua_module_button_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "button", luaopen_button, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_button_desc, "button", lua_module_button_register);
