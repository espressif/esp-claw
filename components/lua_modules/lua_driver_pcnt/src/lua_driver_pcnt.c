/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_pcnt.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#if SOC_PCNT_SUPPORTED

#include "driver/pulse_cnt.h"

#define LUA_DRIVER_PCNT_METATABLE          "pcnt.unit"
#define LUA_DRIVER_PCNT_DEFAULT_LOW_LIMIT  (-32768)
#define LUA_DRIVER_PCNT_DEFAULT_HIGH_LIMIT 32767
#define LUA_DRIVER_PCNT_DEF_GLITCH_NS      1000
#define LUA_DRIVER_PCNT_EVENT_Q_SIZE       16

static const char *TAG = "lua_driver_pcnt";

typedef struct {
    int watch_point_value;
    pcnt_unit_zero_cross_mode_t zero_cross_mode;
} lua_pcnt_event_t;

typedef struct {
    pcnt_channel_handle_t handle;
    claw_lua_hw_lease_t lease;
    int gpios[2];
} lua_driver_pcnt_channel_t;

typedef struct {
    claw_lua_hw_handle_t base;
    pcnt_unit_handle_t unit;
    claw_lua_event_queue_handle_t event_queue;
    lua_driver_pcnt_channel_t *channels;
    size_t channel_count;
    size_t channel_capacity;
    int low_limit;
    int high_limit;
    bool accum_count;
    bool enabled;
    bool running;
} lua_driver_pcnt_ud_t;

typedef struct {
    pcnt_chan_config_t chan_config;
    pcnt_channel_edge_action_t pos_edge;
    pcnt_channel_edge_action_t neg_edge;
    pcnt_channel_level_action_t high_level;
    pcnt_channel_level_action_t low_level;
} lua_driver_pcnt_channel_config_t;

static bool IRAM_ATTR lua_driver_pcnt_on_reach_cb(pcnt_unit_handle_t unit,
                                                  const pcnt_watch_event_data_t *edata,
                                                  void *user_ctx)
{
    (void)unit;
    if (!edata || !user_ctx) {
        return false;
    }
    lua_pcnt_event_t evt = {
        .watch_point_value = edata->watch_point_value,
        .zero_cross_mode = edata->zero_cross_mode,
    };
    bool yield = false;
    (void)claw_lua_event_queue_push_from_isr((claw_lua_event_queue_handle_t)user_ctx, &evt, &yield);
    return yield;
}

static lua_driver_pcnt_ud_t *lua_driver_pcnt_get_ud(lua_State *L, int idx)
{
    lua_driver_pcnt_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_PCNT_METATABLE);
    if (!ud->unit) {
        luaL_error(L, "pcnt.unit: closed handle");
    }
    return ud;
}

static bool lua_driver_pcnt_has_field(lua_State *L, int table_idx, const char *name)
{
    lua_getfield(L, table_idx, name);
    bool has_field = !lua_isnil(L, -1);
    lua_pop(L, 1);
    return has_field;
}

static bool lua_driver_pcnt_table_has_channel_config(lua_State *L, int table_idx)
{
    return lua_driver_pcnt_has_field(L, table_idx, "edge_gpio") ||
           lua_driver_pcnt_has_field(L, table_idx, "level_gpio");
}

static const char *const s_pcnt_chan_opt_keys[] = {
    "edge_gpio", "level_gpio", "invert_edge", "invert_level",
    "pos_edge", "neg_edge", "high_level", "low_level", NULL
};

static void lua_driver_pcnt_resolve_channel_config(lua_State *L,
                                                   int table_idx,
                                                   lua_driver_pcnt_channel_config_t *out_config)
{
    static const char *const s_edge_names[] = { "hold", "increase", "decrease", NULL };
    static const pcnt_channel_edge_action_t s_edge_actions[] = {
        PCNT_CHANNEL_EDGE_ACTION_HOLD, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE
    };
    static const char *const s_level_names[] = { "keep", "inverse", "hold", NULL };
    static const pcnt_channel_level_action_t s_level_actions[] = {
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE, PCNT_CHANNEL_LEVEL_ACTION_HOLD
    };

    memset(out_config, 0, sizeof(*out_config));

    out_config->chan_config.edge_gpio_num = (int)claw_lua_hw_opt_int_field(
                                                L, table_idx, "edge_gpio", -1, -1, SOC_GPIO_PIN_COUNT - 1);
    out_config->chan_config.level_gpio_num = (int)claw_lua_hw_opt_int_field(
                                                 L, table_idx, "level_gpio", -1, -1, SOC_GPIO_PIN_COUNT - 1);
    if (out_config->chan_config.edge_gpio_num != -1 &&
            !GPIO_IS_VALID_GPIO(out_config->chan_config.edge_gpio_num)) {
        luaL_error(L, "pcnt invalid edge_gpio %d", out_config->chan_config.edge_gpio_num);
    }
    if (out_config->chan_config.level_gpio_num != -1 &&
            !GPIO_IS_VALID_GPIO(out_config->chan_config.level_gpio_num)) {
        luaL_error(L, "pcnt invalid level_gpio %d", out_config->chan_config.level_gpio_num);
    }
    out_config->chan_config.flags.invert_edge_input = claw_lua_hw_opt_bool_field(L, table_idx, "invert_edge", false);
    out_config->chan_config.flags.invert_level_input = claw_lua_hw_opt_bool_field(L, table_idx, "invert_level", false);

    out_config->pos_edge = s_edge_actions[claw_lua_hw_opt_enum_field(L, table_idx, "pos_edge", s_edge_names, 1)];
    out_config->neg_edge = s_edge_actions[claw_lua_hw_opt_enum_field(L, table_idx, "neg_edge", s_edge_names, 0)];
    out_config->high_level = s_level_actions[claw_lua_hw_opt_enum_field(L, table_idx, "high_level", s_level_names, 0)];
    out_config->low_level = s_level_actions[claw_lua_hw_opt_enum_field(L, table_idx, "low_level", s_level_names, 0)];
}

static esp_err_t lua_driver_pcnt_destroy(void *raw)
{
    lua_driver_pcnt_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = ESP_OK;
    if (ud->running && ud->unit) {
        esp_err_t err = pcnt_unit_stop(ud->unit);
        if (err == ESP_OK) {
            ud->running = false;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->enabled && ud->unit) {
        esp_err_t err = pcnt_unit_disable(ud->unit);
        if (err == ESP_OK) {
            ud->enabled = false;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    bool all_channels_deleted = true;
    for (size_t i = 0; i < ud->channel_count; ++i) {
        if (ud->channels[i].handle) {
            esp_err_t err = pcnt_del_channel(ud->channels[i].handle);
            if (err == ESP_OK) {
                ud->channels[i].handle = NULL;
            } else {
                all_channels_deleted = false;
                if (first_err == ESP_OK) {
                    first_err = err;
                }
            }
        }
        if (!ud->channels[i].handle) {
            esp_err_t err = claw_lua_hw_release(&ud->channels[i].lease);
            if (err != ESP_OK && first_err == ESP_OK) {
                first_err = err;
            }
        }
    }
    if (ud->unit) {
        esp_err_t err = pcnt_del_unit(ud->unit);
        if (err == ESP_OK) {
            ud->unit = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->event_queue && !ud->unit) {
        claw_lua_event_queue_delete(ud->event_queue);
        ud->event_queue = NULL;
    }
    if (all_channels_deleted && !ud->unit) {
        free(ud->channels);
        ud->channels = NULL;
        ud->channel_count = ud->channel_capacity = 0;
    }
    return first_err;
}

static bool lua_driver_pcnt_owns_gpio(lua_driver_pcnt_ud_t *ud, int gpio)
{
    for (size_t i = 0; i < ud->channel_count; ++i) {
        if (ud->channels[i].gpios[0] == gpio || ud->channels[i].gpios[1] == gpio) {
            return true;
        }
    }
    return false;
}

static esp_err_t lua_driver_pcnt_add_resolved_channel(lua_State *L, lua_driver_pcnt_ud_t *ud,
                                                      const lua_driver_pcnt_channel_config_t *config)
{
    if (ud->enabled) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ud->channel_count == ud->channel_capacity) {
        if (ud->channel_capacity > SIZE_MAX / (2 * sizeof(*ud->channels))) {
            return ESP_ERR_NO_MEM;
        }
        size_t capacity = ud->channel_capacity ? ud->channel_capacity * 2 : 2;
        void *channels = realloc(ud->channels, capacity * sizeof(*ud->channels));
        if (!channels) {
            return ESP_ERR_NO_MEM;
        }
        ud->channels = channels;
        ud->channel_capacity = capacity;
    }
    lua_driver_pcnt_channel_t *channel = &ud->channels[ud->channel_count];
    memset(channel, 0, sizeof(*channel));
    channel->gpios[0] = config->chan_config.edge_gpio_num;
    channel->gpios[1] = config->chan_config.level_gpio_num;
    char edge_key[CLAW_HW_KEY_SIZE], level_key[CLAW_HW_KEY_SIZE];
    const char *keys[2];
    size_t count = 0;
    if (channel->gpios[0] >= 0 && !lua_driver_pcnt_owns_gpio(ud, channel->gpios[0])) {
        keys[count++] = claw_hw_key_gpio(edge_key, sizeof(edge_key), channel->gpios[0]);
    }
    if (channel->gpios[1] >= 0 && channel->gpios[1] != channel->gpios[0] &&
            !lua_driver_pcnt_owns_gpio(ud, channel->gpios[1])) {
        keys[count++] = claw_hw_key_gpio(level_key, sizeof(level_key), channel->gpios[1]);
    }
    esp_err_t err = count ? claw_lua_hw_claim(L, &channel->lease, NULL, keys, count) : ESP_OK;
    if (err != ESP_OK) {
        return err;
    }
    /* Retain the slot before SDK calls so failed cleanup remains reachable. */
    ++ud->channel_count;
    err = pcnt_new_channel(ud->unit, &config->chan_config, &channel->handle);
    if (err == ESP_OK) {
        err = pcnt_channel_set_edge_action(channel->handle, config->pos_edge, config->neg_edge);
    }
    if (err == ESP_OK) {
        err = pcnt_channel_set_level_action(channel->handle, config->high_level, config->low_level);
    }
    if (err != ESP_OK) {
        esp_err_t cleanup = channel->handle ? pcnt_del_channel(channel->handle) : ESP_OK;
        if (cleanup == ESP_OK) {
            channel->handle = NULL;
            cleanup = claw_lua_hw_release(&channel->lease);
        }
        if (cleanup == ESP_OK) {
            --ud->channel_count;
        } else {
            ud->base.closing = true;
            ESP_LOGE(TAG, "channel rollback retained: %s", esp_err_to_name(cleanup));
        }
    }
    return err;
}

static lua_driver_pcnt_ud_t *lua_driver_pcnt_create_unit(lua_State *L, int low_limit, int high_limit,
                                                         bool accum_count, bool has_glitch_filter,
                                                         uint32_t glitch_ns)
{
    if (low_limit >= 0) {
        luaL_error(L, "pcnt low_limit must be lower than 0");
    }
    if (high_limit <= 0) {
        luaL_error(L, "pcnt high_limit must be higher than 0");
    }
    if (low_limit >= high_limit) {
        luaL_error(L, "pcnt low_limit must be lower than high_limit");
    }

    pcnt_unit_config_t unit_config = {
        .low_limit = low_limit,
        .high_limit = high_limit,
        .intr_priority = 0,
        .flags = { .accum_count = accum_count },
    };

    lua_driver_pcnt_ud_t *ud = (lua_driver_pcnt_ud_t *)lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    ud->low_limit = low_limit;
    ud->high_limit = high_limit;
    ud->accum_count = accum_count;
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_PCNT_METATABLE, lua_driver_pcnt_destroy);

    esp_err_t err = pcnt_new_unit(&unit_config, &ud->unit);
    if (err != ESP_OK) {
        ud->unit = NULL;
        claw_lua_hw_check_err(L, err, "pcnt new unit");
    }

    const claw_lua_event_queue_config_t qcfg = {
        .capacity = LUA_DRIVER_PCNT_EVENT_Q_SIZE,
        .item_size = sizeof(lua_pcnt_event_t),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        .kind = "pcnt.events",
    };
    err = claw_lua_event_queue_create(NULL, &qcfg, &ud->event_queue);
    if (err == ESP_OK) {
        pcnt_event_callbacks_t cbs = { .on_reach = lua_driver_pcnt_on_reach_cb };
        /* Register ISR callbacks while the unit is disabled. */
        err = pcnt_unit_register_event_callbacks(ud->unit, &cbs, ud->event_queue);
    }
    claw_lua_hw_handle_attach(L, &ud->base);
    if (err != ESP_OK) {
        (void)lua_driver_pcnt_destroy(ud);
        claw_lua_hw_check_err(L, err, "pcnt event setup");
    }

    if (accum_count) {
        /* ESP-IDF only enables overflow accumulation when the limit watch points are explicitly added. */
        err = pcnt_unit_add_watch_point(ud->unit, low_limit);
        if (err == ESP_OK) {
            err = pcnt_unit_add_watch_point(ud->unit, high_limit);
        }
        if (err != ESP_OK) {
            (void)lua_driver_pcnt_destroy(ud);
            claw_lua_hw_check_err(L, err, "pcnt accum watch point");
        }
    }

    if (has_glitch_filter) {
        pcnt_glitch_filter_config_t filter_config = { .max_glitch_ns = glitch_ns };
        err = pcnt_unit_set_glitch_filter(ud->unit, &filter_config);
        if (err != ESP_OK) {
            (void)lua_driver_pcnt_destroy(ud);
            claw_lua_hw_check_err(L, err, "pcnt glitch filter");
        }
    }

    return ud;
}

static int lua_driver_pcnt_add_channel(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 2, s_pcnt_chan_opt_keys, "pcnt:add_channel");

    lua_driver_pcnt_channel_config_t config;
    lua_driver_pcnt_resolve_channel_config(L, 2, &config);
    esp_err_t err = lua_driver_pcnt_add_resolved_channel(L, ud, &config);
    claw_lua_hw_check_err(L, err, "pcnt add_channel");

    lua_settop(L, 1);
    return 1;
}

static int lua_driver_pcnt_new(lua_State *L)
{
    static const char *const s_pcnt_opt_keys[] = {
        "low_limit", "high_limit", "accum_count", "glitch_ns",
        "edge_gpio", "level_gpio", "invert_edge", "invert_level",
        "pos_edge", "neg_edge", "high_level", "low_level", NULL
    };

    luaL_checktype(L, 1, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 1, s_pcnt_opt_keys, "pcnt.new");

    int low_limit = (int)claw_lua_hw_opt_int_field(
                        L, 1, "low_limit", LUA_DRIVER_PCNT_DEFAULT_LOW_LIMIT, INT_MIN, INT_MAX);
    int high_limit = (int)claw_lua_hw_opt_int_field(
                         L, 1, "high_limit", LUA_DRIVER_PCNT_DEFAULT_HIGH_LIMIT, INT_MIN, INT_MAX);
    bool accum_count = claw_lua_hw_opt_bool_field(L, 1, "accum_count", false);
    bool has_channel_config = lua_driver_pcnt_table_has_channel_config(L, 1);

    lua_Integer glitch_val = claw_lua_hw_opt_int_field(L, 1, "glitch_ns", -1, 0, UINT32_MAX);
    bool has_glitch_filter = glitch_val >= 0;
    uint32_t glitch_ns = has_glitch_filter ? (uint32_t)glitch_val : 0;

    lua_driver_pcnt_channel_config_t init_channel_cfg;
    if (has_channel_config) {
        lua_driver_pcnt_resolve_channel_config(L, 1, &init_channel_cfg);
    }

    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_create_unit(
                                   L, low_limit, high_limit, accum_count, has_glitch_filter, glitch_ns);

    if (has_channel_config) {
        esp_err_t err = lua_driver_pcnt_add_resolved_channel(L, ud, &init_channel_cfg);
        if (err != ESP_OK) {
            (void)lua_driver_pcnt_destroy(ud);
            claw_lua_hw_check_err(L, err, "pcnt add initial channel");
        }
    }

    return 1;
}

static int lua_driver_pcnt_quadrature(lua_State *L)
{
    static const char *const s_quad_opt_keys[] = {
        "gpio_a", "gpio_b", "mode", "low_limit", "high_limit", "accum_count", "glitch_ns", NULL
    };
    static const char *const s_quad_modes[] = { "1x", "2x", "4x", NULL };

    luaL_checktype(L, 1, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 1, s_quad_opt_keys, "pcnt.quadrature");

    int gpio_a = (int)claw_lua_hw_opt_int_field(L, 1, "gpio_a", -1, 0, SOC_GPIO_PIN_COUNT - 1);
    int gpio_b = (int)claw_lua_hw_opt_int_field(L, 1, "gpio_b", -1, 0, SOC_GPIO_PIN_COUNT - 1);
    if (gpio_a < 0 || gpio_b < 0 || !GPIO_IS_VALID_GPIO(gpio_a) || !GPIO_IS_VALID_GPIO(gpio_b)) {
        return luaL_error(L, "pcnt.quadrature: invalid GPIO");
    }
    if (gpio_a == gpio_b) {
        return luaL_error(L, "pcnt.quadrature: gpio_a and gpio_b must be different");
    }

    int quad_mode = claw_lua_hw_opt_enum_field(L, 1, "mode", s_quad_modes, 2);
    int low_limit = (int)claw_lua_hw_opt_int_field(
                        L, 1, "low_limit", LUA_DRIVER_PCNT_DEFAULT_LOW_LIMIT, INT_MIN, INT_MAX);
    int high_limit = (int)claw_lua_hw_opt_int_field(
                         L, 1, "high_limit", LUA_DRIVER_PCNT_DEFAULT_HIGH_LIMIT, INT_MIN, INT_MAX);
    bool accum_count = claw_lua_hw_opt_bool_field(L, 1, "accum_count", true);
    uint32_t glitch_ns = (uint32_t)claw_lua_hw_opt_int_field(
                             L, 1, "glitch_ns", LUA_DRIVER_PCNT_DEF_GLITCH_NS, 0, INT32_MAX);

    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_create_unit(
                                   L, low_limit, high_limit, accum_count, glitch_ns > 0, glitch_ns);

    lua_driver_pcnt_channel_config_t ch0 = {
        .chan_config = { .edge_gpio_num = gpio_a, .level_gpio_num = gpio_b },
        .pos_edge = PCNT_CHANNEL_EDGE_ACTION_DECREASE,
        .neg_edge = (quad_mode == 0) ? PCNT_CHANNEL_EDGE_ACTION_HOLD : PCNT_CHANNEL_EDGE_ACTION_INCREASE,
        .high_level = PCNT_CHANNEL_LEVEL_ACTION_KEEP,
        .low_level = PCNT_CHANNEL_LEVEL_ACTION_INVERSE,
    };
    esp_err_t err = lua_driver_pcnt_add_resolved_channel(L, ud, &ch0);
    if (err == ESP_OK && quad_mode == 2) {
        lua_driver_pcnt_channel_config_t ch1 = {
            .chan_config = { .edge_gpio_num = gpio_b, .level_gpio_num = gpio_a },
            .pos_edge = PCNT_CHANNEL_EDGE_ACTION_INCREASE,
            .neg_edge = PCNT_CHANNEL_EDGE_ACTION_DECREASE,
            .high_level = PCNT_CHANNEL_LEVEL_ACTION_KEEP,
            .low_level = PCNT_CHANNEL_LEVEL_ACTION_INVERSE,
        };
        err = lua_driver_pcnt_add_resolved_channel(L, ud, &ch1);
    }
    if (err != ESP_OK) {
        (void)lua_driver_pcnt_destroy(ud);
        claw_lua_hw_check_err(L, err, "pcnt.quadrature");
    }

    return 1;
}

static int lua_driver_pcnt_enable(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    if (!ud->enabled) {
        claw_lua_hw_check_err(L, pcnt_unit_enable(ud->unit), "pcnt enable");
        ud->enabled = true;
    }
    return 0;
}

static int lua_driver_pcnt_disable(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    if (ud->running) {
        claw_lua_hw_check_err(L, pcnt_unit_stop(ud->unit), "pcnt stop");
        ud->running = false;
    }
    if (ud->enabled) {
        claw_lua_hw_check_err(L, pcnt_unit_disable(ud->unit), "pcnt disable");
        ud->enabled = false;
    }
    return 0;
}

static int lua_driver_pcnt_start(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    if (!ud->enabled) {
        claw_lua_hw_check_err(L, pcnt_unit_enable(ud->unit), "pcnt enable");
        ud->enabled = true;
    }
    if (!ud->running) {
        claw_lua_hw_check_err(L, pcnt_unit_start(ud->unit), "pcnt start");
        ud->running = true;
    }
    return 0;
}

static int lua_driver_pcnt_stop(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    if (ud->running) {
        claw_lua_hw_check_err(L, pcnt_unit_stop(ud->unit), "pcnt stop");
        ud->running = false;
    }
    return 0;
}

static int lua_driver_pcnt_clear(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    claw_lua_hw_check_err(L, pcnt_unit_clear_count(ud->unit), "pcnt clear");
    return 0;
}

static int lua_driver_pcnt_get_count(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    int count = 0;
    claw_lua_hw_check_err(L, pcnt_unit_get_count(ud->unit, &count), "pcnt get_count");
    lua_pushinteger(L, count);
    return 1;
}

static int lua_driver_pcnt_add_watch_point(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    lua_Integer val = claw_lua_hw_check_int_range(L, 2, ud->low_limit, ud->high_limit, "pcnt watch_point");
    claw_lua_hw_check_err(L, pcnt_unit_add_watch_point(ud->unit, (int)val), "pcnt add_watch_point");
    return 0;
}

static int lua_driver_pcnt_remove_watch_point(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    lua_Integer val = claw_lua_hw_check_int_range(L, 2, ud->low_limit, ud->high_limit, "pcnt watch_point");
    claw_lua_hw_check_err(L, pcnt_unit_remove_watch_point(ud->unit, (int)val), "pcnt remove_watch_point");
    return 0;
}

static const char *lua_driver_pcnt_zero_cross_name(pcnt_unit_zero_cross_mode_t mode)
{
    switch (mode) {
    case PCNT_UNIT_ZERO_CROSS_POS_ZERO:
        return "pos_zero";
    case PCNT_UNIT_ZERO_CROSS_NEG_ZERO:
        return "neg_zero";
    case PCNT_UNIT_ZERO_CROSS_NEG_POS:
        return "neg_pos";
    case PCNT_UNIT_ZERO_CROSS_POS_NEG:
        return "pos_neg";
    default:
        return "none";
    }
}

static int lua_driver_pcnt_wait_event(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    lua_pcnt_event_t evt = {0};
    if (!claw_lua_hw_wait_event(L, ud->event_queue, 2, &evt)) {
        return 2;
    }

    lua_createtable(L, 0, 2);
    lua_pushinteger(L, evt.watch_point_value);
    lua_setfield(L, -2, "value");
    lua_pushstring(L, lua_driver_pcnt_zero_cross_name(evt.zero_cross_mode));
    lua_setfield(L, -2, "zero_cross");
    return 1;
}

static int lua_driver_pcnt_info(lua_State *L)
{
    lua_driver_pcnt_ud_t *ud = lua_driver_pcnt_get_ud(L, 1);
    lua_newtable(L);
    lua_pushinteger(L, ud->low_limit);
    lua_setfield(L, -2, "low_limit");
    lua_pushinteger(L, ud->high_limit);
    lua_setfield(L, -2, "high_limit");
    lua_pushboolean(L, ud->accum_count);
    lua_setfield(L, -2, "accum_count");
    lua_pushboolean(L, ud->enabled);
    lua_setfield(L, -2, "enabled");
    lua_pushboolean(L, ud->running);
    lua_setfield(L, -2, "running");
    lua_pushinteger(L, (lua_Integer)ud->channel_count);
    lua_setfield(L, -2, "channel_count");
    return 1;
}

static bool lua_driver_pcnt_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_driver_pcnt_ud_t *ud =
        (lua_driver_pcnt_ud_t *)luaL_testudata(L, index, LUA_DRIVER_PCNT_METATABLE);
    if (!ud || !ud->unit || ud->base.closing || !ud->event_queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->event_queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_pcnt_wait_adapter = {
    .get_source = lua_driver_pcnt_get_source,
};

int luaopen_pcnt(lua_State *L)
{
    static const luaL_Reg s_methods[] = {
        {"add_channel", lua_driver_pcnt_add_channel},
        {"enable", lua_driver_pcnt_enable},
        {"disable", lua_driver_pcnt_disable},
        {"start", lua_driver_pcnt_start},
        {"stop", lua_driver_pcnt_stop},
        {"clear", lua_driver_pcnt_clear},
        {"get_count", lua_driver_pcnt_get_count},
        {"add_watch_point", lua_driver_pcnt_add_watch_point},
        {"remove_watch_point", lua_driver_pcnt_remove_watch_point},
        {"wait_event", lua_driver_pcnt_wait_event},
        {"info", lua_driver_pcnt_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_pcnt_new},
        {"quadrature", lua_driver_pcnt_quadrature},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_PCNT_METATABLE, s_methods, &s_pcnt_wait_adapter);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_pcnt_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "pcnt", luaopen_pcnt, NULL, NULL);
}

#else

int luaopen_pcnt(lua_State *L)
{
    return luaL_error(L, "pcnt is not supported on this target");
}

esp_err_t lua_driver_pcnt_register(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

#endif /* SOC_PCNT_SUPPORTED */

CLAW_LUA_MODULE_DEFINE(lua_driver_pcnt_desc, "pcnt", lua_driver_pcnt_register);
