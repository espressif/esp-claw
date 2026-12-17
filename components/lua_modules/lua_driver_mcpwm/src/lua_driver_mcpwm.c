/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_mcpwm.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#if SOC_MCPWM_SUPPORTED

#include "driver/mcpwm_prelude.h"

#define LUA_DRIVER_MCPWM_METATABLE             "mcpwm"
#define LUA_DRIVER_MCPWM_MAX_CHANNELS          2
#define LUA_DRIVER_MCPWM_DEFAULT_RESOLUTION_HZ 1000000U
#define LUA_DRIVER_MCPWM_DEFAULT_FREQUENCY_HZ  1000U
#define LUA_DRIVER_MCPWM_DEFAULT_DUTY_PERCENT  50.0
#define LUA_DRIVER_MCPWM_MIN_PERIOD_TICKS      2U
#define LUA_DRIVER_MCPWM_MAX_PERIOD_TICKS      UINT16_MAX

static const char *TAG = "lua_driver_mcpwm";

typedef struct {
    int gpio[LUA_DRIVER_MCPWM_MAX_CHANNELS];
    int group_id;
    bool auto_group;
    uint32_t resolution_hz;
    uint32_t frequency_hz;
    double duty_percent[LUA_DRIVER_MCPWM_MAX_CHANNELS];
    bool invert[LUA_DRIVER_MCPWM_MAX_CHANNELS];
    mcpwm_timer_count_mode_t count_mode;
    bool complementary;
    uint32_t dead_time_ns;
    uint8_t channel_count;
} lua_driver_mcpwm_config_t;

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    mcpwm_timer_handle_t timer;
    mcpwm_oper_handle_t oper;
    mcpwm_cmpr_handle_t comparator[LUA_DRIVER_MCPWM_MAX_CHANNELS];
    mcpwm_gen_handle_t generator[LUA_DRIVER_MCPWM_MAX_CHANNELS];
    lua_driver_mcpwm_config_t config;
    uint32_t period_ticks;
    uint32_t dead_ticks;
    bool timer_enabled;
    bool running;
} lua_driver_mcpwm_ud_t;

static lua_driver_mcpwm_ud_t *lua_driver_mcpwm_get_ud(lua_State *L, int idx)
{
    lua_driver_mcpwm_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_MCPWM_METATABLE);
    if (!ud->timer) {
        luaL_error(L, "mcpwm: closed handle");
    }
    return ud;
}

static uint32_t lua_driver_mcpwm_active_range(mcpwm_timer_count_mode_t count_mode, uint32_t period_ticks)
{
    return (count_mode == MCPWM_TIMER_COUNT_MODE_UP_DOWN) ? (period_ticks / 2U) : period_ticks;
}

static esp_err_t lua_driver_mcpwm_calc_period_ticks(uint32_t resolution_hz,
                                                    uint32_t frequency_hz,
                                                    mcpwm_timer_count_mode_t count_mode,
                                                    uint32_t dead_time_ns,
                                                    uint32_t *period_ticks,
                                                    uint32_t *dead_ticks_out)
{
    if (frequency_hz == 0 || resolution_hz < frequency_hz) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t ticks = resolution_hz / frequency_hz;
    uint32_t peak = lua_driver_mcpwm_active_range(count_mode, ticks);
    if (peak < LUA_DRIVER_MCPWM_MIN_PERIOD_TICKS || peak > LUA_DRIVER_MCPWM_MAX_PERIOD_TICKS) {
        return ESP_ERR_INVALID_ARG;
    }

    uint64_t dead_ticks = ((uint64_t)dead_time_ns * resolution_hz) / 1000000000ULL;
    if (dead_ticks > LUA_DRIVER_MCPWM_MAX_PERIOD_TICKS || dead_ticks >= peak) {
        return ESP_ERR_INVALID_ARG;
    }

    *period_ticks = ticks;
    if (dead_ticks_out) {
        *dead_ticks_out = (uint32_t)dead_ticks;
    }
    return ESP_OK;
}

static esp_err_t lua_driver_mcpwm_apply_generator_actions(mcpwm_gen_handle_t gen,
                                                          mcpwm_cmpr_handle_t cmp,
                                                          mcpwm_timer_count_mode_t count_mode,
                                                          bool invert_actions)
{
    mcpwm_generator_action_t empty_act = invert_actions ? MCPWM_GEN_ACTION_LOW : MCPWM_GEN_ACTION_HIGH;
    mcpwm_generator_action_t up_act = invert_actions ? MCPWM_GEN_ACTION_HIGH : MCPWM_GEN_ACTION_LOW;
    mcpwm_generator_action_t down_act = invert_actions ? MCPWM_GEN_ACTION_LOW : MCPWM_GEN_ACTION_HIGH;

    esp_err_t err = mcpwm_generator_set_action_on_timer_event(
                        gen, MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, empty_act));
    if (err == ESP_OK) {
        err = mcpwm_generator_set_action_on_compare_event(
                  gen, MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, cmp, up_act));
    }
    if (err == ESP_OK && count_mode == MCPWM_TIMER_COUNT_MODE_UP_DOWN) {
        err = mcpwm_generator_set_action_on_compare_event(
                  gen, MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_DOWN, cmp, down_act));
    }
    return err;
}

static esp_err_t lua_driver_mcpwm_set_dead_time(lua_driver_mcpwm_ud_t *ud, bool enable)
{
    if (!ud->config.complementary || ud->dead_ticks == 0 || !ud->generator[0] || !ud->generator[1]) {
        return ESP_OK;
    }
    if (enable) {
        mcpwm_dead_time_config_t red_cfg = { .posedge_delay_ticks = ud->dead_ticks };
        esp_err_t err = mcpwm_generator_set_dead_time(ud->generator[0], ud->generator[0], &red_cfg);
        if (err != ESP_OK) {
            return err;
        }
        mcpwm_dead_time_config_t fed_cfg = {
            .negedge_delay_ticks = ud->dead_ticks,
            .flags.invert_output = true,
        };
        return mcpwm_generator_set_dead_time(ud->generator[0], ud->generator[1], &fed_cfg);
    }

    mcpwm_dead_time_config_t bypass = {0};
    esp_err_t first_err = mcpwm_generator_set_dead_time(ud->generator[1], ud->generator[1], &bypass);
    esp_err_t err = mcpwm_generator_set_dead_time(ud->generator[0], ud->generator[0], &bypass);
    return first_err != ESP_OK ? first_err : err;
}

static uint32_t lua_driver_mcpwm_period_wait_ms(const lua_driver_mcpwm_ud_t *ud)
{
    uint64_t ms = ((uint64_t)ud->period_ticks * 1000ULL + ud->config.resolution_hz - 1ULL) / ud->config.resolution_hz;
    if (ms > UINT32_MAX - 1ULL) {
        return UINT32_MAX;
    }
    return (uint32_t)ms + 1U;
}

static claw_lua_wait_result_t lua_driver_mcpwm_wait_period(lua_State *L, const lua_driver_mcpwm_ud_t *ud)
{
    if (!L) {
        return CLAW_LUA_WAIT_TIMEOUT;
    }
    return claw_lua_wait_one_try(L, NULL, lua_driver_mcpwm_period_wait_ms(ud));
}

static esp_err_t lua_driver_mcpwm_set_compare(lua_driver_mcpwm_ud_t *ud, uint8_t channel, double duty_percent)
{
    if (duty_percent <= 0.0 || duty_percent >= 100.0) {
        return ESP_OK;
    }
    uint32_t range = lua_driver_mcpwm_active_range(ud->config.count_mode, ud->period_ticks);
    uint32_t ticks = (uint32_t)((double)range * duty_percent / 100.0 + 0.5);
    if (ticks == 0) {
        ticks = 1;
    } else if (ticks >= range) {
        ticks = range - 1;
    }
    return mcpwm_comparator_set_compare_value(ud->comparator[channel], ticks);
}

static esp_err_t lua_driver_mcpwm_set_output(lua_driver_mcpwm_ud_t *ud, uint8_t channel, double duty_percent)
{
    int level = duty_percent <= 0.0 ? 0 : (duty_percent >= 100.0 ? 1 : -1);
    esp_err_t err = mcpwm_generator_set_force_level(ud->generator[channel], level, true);
    /* Only force gen_b directly when deadtime is bypassed; otherwise FED drives gen_b from gen_a. */
    if (err == ESP_OK && ud->config.complementary && channel == 0 && ud->generator[1] && ud->dead_ticks == 0) {
        int comp_level = level < 0 ? -1 : (level ^ 1);
        err = mcpwm_generator_set_force_level(ud->generator[1], comp_level, true);
    }
    return err;
}

static esp_err_t lua_driver_mcpwm_stop_output(lua_State *L, lua_driver_mcpwm_ud_t *ud, bool wait, bool *stopped)
{
    if (stopped) {
        *stopped = false;
    }
    esp_err_t first_err = ESP_OK;
    if (ud->config.complementary && ud->dead_ticks > 0 && ud->generator[0] && ud->generator[1]) {
        /* Force and bypass gen_b before touching gen_a so FED inversion never drives gpio_b high. */
        mcpwm_dead_time_config_t bypass = {0};
        first_err = mcpwm_generator_set_force_level(ud->generator[1], ud->config.invert[1] ? 1 : 0, true);
        esp_err_t err = mcpwm_generator_set_dead_time(ud->generator[1], ud->generator[1], &bypass);
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
        }
        err = mcpwm_generator_set_force_level(ud->generator[0], ud->config.invert[0] ? 1 : 0, true);
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
        }
        err = mcpwm_generator_set_dead_time(ud->generator[0], ud->generator[0], &bypass);
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
        }
    } else {
        for (uint8_t i = 0; i < ud->config.channel_count; ++i) {
            if (ud->generator[i]) {
                /* Force the physical GPIO low, including inverted outputs. */
                esp_err_t err = mcpwm_generator_set_force_level(ud->generator[i], ud->config.invert[i] ? 1 : 0, true);
                if (err != ESP_OK && first_err == ESP_OK) {
                    first_err = err;
                }
            }
        }
    }
    if (ud->running && ud->timer) {
        esp_err_t err = mcpwm_timer_start_stop(ud->timer, MCPWM_TIMER_STOP_EMPTY);
        if (err == ESP_OK) {
            ud->running = false;
            if (wait && L && lua_driver_mcpwm_wait_period(L, ud) == CLAW_LUA_WAIT_STOPPED && stopped) {
                *stopped = true;
            }
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    return first_err;
}

static esp_err_t lua_driver_mcpwm_start_output(lua_State *L, lua_driver_mcpwm_ud_t *ud, bool *stopped)
{
    if (stopped) {
        *stopped = false;
    }
    if (ud->running) {
        return ESP_OK;
    }
    uint8_t ctrl_channels = ud->config.complementary ? 1U : ud->config.channel_count;
    for (uint8_t i = 0; i < ctrl_channels; ++i) {
        esp_err_t err = lua_driver_mcpwm_set_compare(ud, i, ud->config.duty_percent[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    esp_err_t err = mcpwm_timer_start_stop(ud->timer, MCPWM_TIMER_START_NO_STOP);
    if (err != ESP_OK) {
        return err;
    }
    ud->running = true;
    /* Keep outputs idle until all shadow compare values have taken effect. */
    if (lua_driver_mcpwm_wait_period(L, ud) == CLAW_LUA_WAIT_STOPPED) {
        (void)lua_driver_mcpwm_stop_output(NULL, ud, false, NULL);
        if (stopped) {
            *stopped = true;
        }
        return ESP_ERR_INVALID_STATE;
    }
    bool comp_dt = ud->config.complementary && ud->dead_ticks > 0;
    if (comp_dt && ud->config.duty_percent[0] >= 100.0) {
        err = lua_driver_mcpwm_set_output(ud, 0, ud->config.duty_percent[0]);
        if (err == ESP_OK) {
            err = lua_driver_mcpwm_set_dead_time(ud, true);
        }
    } else {
        err = comp_dt ? lua_driver_mcpwm_set_dead_time(ud, true) : ESP_OK;
        for (uint8_t i = 0; err == ESP_OK && i < ctrl_channels; ++i) {
            err = lua_driver_mcpwm_set_output(ud, i, ud->config.duty_percent[i]);
        }
    }
    if (err != ESP_OK) {
        (void)lua_driver_mcpwm_stop_output(NULL, ud, false, NULL);
        return err;
    }
    return ESP_OK;
}

static esp_err_t lua_driver_mcpwm_destroy(void *raw)
{
    lua_driver_mcpwm_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = lua_driver_mcpwm_stop_output(NULL, ud, false, NULL);
    if (ud->timer_enabled && ud->timer) {
        esp_err_t err = mcpwm_timer_disable(ud->timer);
        if (err == ESP_OK) {
            ud->timer_enabled = false;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    for (uint8_t i = 0; i < ud->config.channel_count; ++i) {
        if (ud->generator[i]) {
            esp_err_t err = mcpwm_del_generator(ud->generator[i]);
            if (err == ESP_OK) {
                ud->generator[i] = NULL;
            } else if (first_err == ESP_OK) {
                first_err = err;
            }
        }
        if (ud->comparator[i]) {
            esp_err_t err = mcpwm_del_comparator(ud->comparator[i]);
            if (err == ESP_OK) {
                ud->comparator[i] = NULL;
            } else if (first_err == ESP_OK) {
                first_err = err;
            }
        }
    }
    if (ud->oper) {
        esp_err_t err = mcpwm_del_operator(ud->oper);
        if (err == ESP_OK) {
            ud->oper = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->timer) {
        esp_err_t err = mcpwm_del_timer(ud->timer);
        if (err == ESP_OK) {
            ud->timer = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (!ud->timer && !ud->oper) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

/* Some SDK revisions expose this API; the 6.2 development SDK may not.
 * Probe the symbol instead of assuming availability from its version number. */
extern esp_err_t mcpwm_timer_get_resolution(mcpwm_timer_handle_t timer, uint32_t *resolution_hz) __attribute__((weak));

static esp_err_t lua_driver_mcpwm_create(lua_driver_mcpwm_ud_t *ud)
{
    esp_err_t err = lua_driver_mcpwm_calc_period_ticks(
                        ud->config.resolution_hz, ud->config.frequency_hz,
                        ud->config.count_mode, ud->config.dead_time_ns,
                        &ud->period_ticks, &ud->dead_ticks);
    if (err != ESP_OK) {
        return err;
    }

    esp_err_t timer_err = ESP_ERR_NOT_FOUND;
    mcpwm_timer_config_t timer_config = {
        .group_id = ud->config.group_id,
        .clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT,
        .resolution_hz = ud->config.resolution_hz,
        .count_mode = ud->config.count_mode,
        .period_ticks = ud->period_ticks,
        /* Period changes are only made while the timer is stopped. */
        .flags.update_period_on_empty = false,
    };
    if (ud->config.auto_group) {
        for (int gid = 0; ; ++gid) {
            timer_config.group_id = gid;
            timer_err = mcpwm_new_timer(&timer_config, &ud->timer);
            if (timer_err == ESP_OK) {
                ud->config.group_id = gid;
                break;
            }
            ud->timer = NULL;
            if ((timer_err == ESP_ERR_INVALID_ARG && gid > 0) || timer_err != ESP_ERR_NOT_FOUND) {
                if (timer_err == ESP_ERR_INVALID_ARG) {
                    timer_err = ESP_ERR_NOT_FOUND;
                }
                break;
            }
        }
    } else {
        timer_err = mcpwm_new_timer(&timer_config, &ud->timer);
        if (timer_err != ESP_OK) {
            ud->timer = NULL;
        }
    }
    if (timer_err != ESP_OK) {
        return timer_err;
    }

    if (mcpwm_timer_get_resolution) {
        err = mcpwm_timer_get_resolution(ud->timer, &ud->config.resolution_hz);
        if (err != ESP_OK) {
            return err;
        }
    } else {
        ESP_LOGW(TAG, "using requested resolution; hardware rounding may affect PWM frequency");
    }
    err = lua_driver_mcpwm_calc_period_ticks(
              ud->config.resolution_hz, ud->config.frequency_hz,
              ud->config.count_mode, ud->config.dead_time_ns,
              &ud->period_ticks, &ud->dead_ticks);
    if (err == ESP_OK) {
        err = mcpwm_timer_set_period(ud->timer, ud->period_ticks);
    }
    if (err == ESP_OK) {
        mcpwm_operator_config_t operator_config = { .group_id = ud->config.group_id };
        err = mcpwm_new_operator(&operator_config, &ud->oper);
    }
    if (err == ESP_OK) {
        err = mcpwm_operator_connect_timer(ud->oper, ud->timer);
    }
    if (err != ESP_OK) {
        return err;
    }

    uint8_t ctrl_channels = ud->config.complementary ? 1U : ud->config.channel_count;
    for (uint8_t i = 0; i < ud->config.channel_count; ++i) {
        if (i < ctrl_channels) {
            mcpwm_comparator_config_t comparator_config = { .flags.update_cmp_on_tez = true };
            err = mcpwm_new_comparator(ud->oper, &comparator_config, &ud->comparator[i]);
            if (err != ESP_OK) {
                return err;
            }
        }
        mcpwm_generator_config_t generator_config = {
            .gen_gpio_num = ud->config.gpio[i],
            .flags.invert_pwm = ud->config.invert[i],
        };
        err = mcpwm_new_generator(ud->oper, &generator_config, &ud->generator[i]);
        if (err == ESP_OK) {
            err = mcpwm_generator_set_force_level(ud->generator[i], ud->config.invert[i] ? 1 : 0, true);
        }
        if (err == ESP_OK && (i < ctrl_channels || (ud->config.complementary && ud->dead_ticks == 0))) {
            mcpwm_cmpr_handle_t cmp = ud->comparator[i < ctrl_channels ? i : 0];
            bool inv = ud->config.complementary && i == 1;
            err = lua_driver_mcpwm_apply_generator_actions(ud->generator[i], cmp, ud->config.count_mode, inv);
        }
        if (err != ESP_OK) {
            return err;
        }
    }

    err = mcpwm_timer_enable(ud->timer);
    if (err == ESP_OK) {
        ud->timer_enabled = true;
    }
    return err;
}

static int lua_driver_mcpwm_check_gpio(lua_State *L, int idx)
{
    int gpio = (int)claw_lua_hw_check_int_range(L, idx, 0, GPIO_NUM_MAX - 1, "gpio");
    luaL_argcheck(L, GPIO_IS_VALID_OUTPUT_GPIO(gpio), idx, "invalid output GPIO");
    return gpio;
}

static void lua_driver_mcpwm_parse_config(lua_State *L, int idx, lua_driver_mcpwm_config_t *config)
{
    static const char *const s_mcpwm_opt_keys[] = {
        "gpio",
        "gpio_a",
        "gpio_b",
        "group_id",
        "resolution_hz",
        "frequency_hz",
        "duty_percent",
        "duty_percent_b",
        "invert",
        "invert_b",
        "count_mode",
        "complementary",
        "dead_time_ns",
        NULL
    };
    static const char *const s_count_mode_names[] = { "up", "up_down", NULL };

    luaL_checktype(L, idx, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, idx, s_mcpwm_opt_keys, "mcpwm.new");

    *config = (lua_driver_mcpwm_config_t) {
        .group_id = -1,
        .auto_group = true,
        .resolution_hz = LUA_DRIVER_MCPWM_DEFAULT_RESOLUTION_HZ,
        .frequency_hz = LUA_DRIVER_MCPWM_DEFAULT_FREQUENCY_HZ,
        .count_mode = MCPWM_TIMER_COUNT_MODE_UP,
        .channel_count = 1,
        .gpio = { -1, -1 },
    };

    lua_getfield(L, idx, "gpio");
    lua_getfield(L, idx, "gpio_a");
    bool has_gpio = !lua_isnil(L, -2);
    bool has_gpio_a = !lua_isnil(L, -1);
    if (has_gpio && has_gpio_a) {
        luaL_error(L, "mcpwm.new: gpio and gpio_a are mutually exclusive");
    }
    if (!has_gpio && !has_gpio_a) {
        luaL_error(L, "mcpwm.new: gpio or gpio_a is required");
    }
    config->gpio[0] = lua_driver_mcpwm_check_gpio(L, has_gpio ? -2 : -1);
    lua_pop(L, 2);

    lua_getfield(L, idx, "gpio_b");
    if (!lua_isnil(L, -1)) {
        config->gpio[1] = lua_driver_mcpwm_check_gpio(L, -1);
        config->channel_count = 2;
    }
    lua_pop(L, 1);

    config->group_id = (int)claw_lua_hw_opt_int_field(L, idx, "group_id", -1, 0, INT_MAX);
    config->auto_group = (config->group_id < 0);
    config->resolution_hz = (uint32_t)claw_lua_hw_opt_int_field(
                                L, idx, "resolution_hz", LUA_DRIVER_MCPWM_DEFAULT_RESOLUTION_HZ, 1, UINT32_MAX);
    config->frequency_hz = (uint32_t)claw_lua_hw_opt_int_field(
                               L, idx, "frequency_hz", LUA_DRIVER_MCPWM_DEFAULT_FREQUENCY_HZ, 1, UINT32_MAX);
    config->duty_percent[0] = claw_lua_hw_opt_finite_range(
                                  L, idx, "duty_percent", LUA_DRIVER_MCPWM_DEFAULT_DUTY_PERCENT, 0.0, 100.0);
    lua_getfield(L, idx, "duty_percent_b");
    bool has_duty_b = !lua_isnil(L, -1);
    lua_pop(L, 1);
    config->duty_percent[1] = claw_lua_hw_opt_finite_range(
                                  L, idx, "duty_percent_b", LUA_DRIVER_MCPWM_DEFAULT_DUTY_PERCENT, 0.0, 100.0);
    config->invert[0] = claw_lua_hw_opt_bool_field(L, idx, "invert", false);
    config->invert[1] = claw_lua_hw_opt_bool_field(L, idx, "invert_b", false);
    int mode_idx = claw_lua_hw_opt_enum_field(L, idx, "count_mode", s_count_mode_names, 0);
    config->count_mode = mode_idx == 1 ? MCPWM_TIMER_COUNT_MODE_UP_DOWN : MCPWM_TIMER_COUNT_MODE_UP;
    config->complementary = claw_lua_hw_opt_bool_field(L, idx, "complementary", false);
    config->dead_time_ns = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "dead_time_ns", 0, 0, INT32_MAX);

    if (config->complementary && config->channel_count != 2) {
        luaL_error(L, "mcpwm.new: complementary mode requires gpio_b");
    }
    if (config->dead_time_ns > 0 && !config->complementary) {
        luaL_error(L, "mcpwm.new: dead_time_ns requires complementary=true");
    }
    if (config->complementary && has_duty_b) {
        luaL_error(L, "mcpwm.new: duty_percent_b cannot be set in complementary mode");
    }
    if (config->resolution_hz < config->frequency_hz) {
        luaL_error(L, "mcpwm.new: resolution_hz must be >= frequency_hz");
    }
    if (config->channel_count == 2 && config->gpio[0] == config->gpio[1]) {
        luaL_error(L, "mcpwm.new: gpio and gpio_b must be different");
    }
}

static uint8_t lua_driver_mcpwm_get_channel_index(lua_State *L, lua_driver_mcpwm_ud_t *ud, int arg_idx)
{
    return (uint8_t)(claw_lua_hw_check_int_range(L, arg_idx, 1, ud->config.channel_count, "channel") - 1);
}

static int lua_driver_mcpwm_start(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    bool stopped = false;
    esp_err_t err = lua_driver_mcpwm_start_output(L, ud, &stopped);
    if (stopped) {
        claw_lua_runtime_check_interrupt(L);
    }
    claw_lua_hw_check_err(L, err, "mcpwm start");
    return 0;
}

static int lua_driver_mcpwm_stop(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    bool stopped = false;
    esp_err_t err = lua_driver_mcpwm_stop_output(L, ud, true, &stopped);
    if (stopped) {
        claw_lua_runtime_check_interrupt(L);
    }
    claw_lua_hw_check_err(L, err, "mcpwm stop");
    return 0;
}

static int lua_driver_mcpwm_set_enabled(lua_State *L)
{
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    return lua_toboolean(L, 2) ? lua_driver_mcpwm_start(L) : lua_driver_mcpwm_stop(L);
}

static int lua_driver_mcpwm_set_duty(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    uint8_t channel = 0;
    double duty_percent = 0.0;

    if (!lua_isnoneornil(L, 3)) {
        channel = lua_driver_mcpwm_get_channel_index(L, ud, 2);
        duty_percent = claw_lua_hw_check_finite_range(L, 3, 0.0, 100.0, "duty_percent");
    } else {
        duty_percent = claw_lua_hw_check_finite_range(L, 2, 0.0, 100.0, "duty_percent");
    }

    if (ud->config.complementary && channel != 0) {
        return luaL_error(L, "mcpwm: channel 2 is derived from channel 1 in complementary mode");
    }

    if (ud->running) {
        esp_err_t err = lua_driver_mcpwm_set_compare(ud, channel, duty_percent);
        if (err == ESP_OK) {
            double old_duty = ud->config.duty_percent[channel];
            if ((old_duty <= 0.0 || old_duty >= 100.0) && duty_percent > 0.0 && duty_percent < 100.0) {
                if (lua_driver_mcpwm_wait_period(L, ud) == CLAW_LUA_WAIT_STOPPED) {
                    claw_lua_runtime_check_interrupt(L);
                }
            }
            err = lua_driver_mcpwm_set_output(ud, channel, duty_percent);
        }
        if (err != ESP_OK) {
            (void)lua_driver_mcpwm_stop_output(NULL, ud, false, NULL);
            claw_lua_hw_check_err(L, err, "mcpwm set_duty");
        }
    }
    ud->config.duty_percent[channel] = duty_percent;
    return 0;
}

static int lua_driver_mcpwm_set_frequency(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    uint32_t frequency_hz = (uint32_t)claw_lua_hw_check_int_range(L, 2, 1, UINT32_MAX, "frequency_hz");

    uint32_t period_ticks = 0;
    uint32_t dead_ticks = 0;
    esp_err_t err = lua_driver_mcpwm_calc_period_ticks(
                        ud->config.resolution_hz, frequency_hz,
                        ud->config.count_mode, ud->config.dead_time_ns,
                        &period_ticks, &dead_ticks);
    claw_lua_hw_check_err(L, err, "mcpwm set_frequency");

    bool restart = ud->running;
    bool stopped = false;
    err = lua_driver_mcpwm_stop_output(L, ud, true, &stopped);
    if (stopped) {
        claw_lua_runtime_check_interrupt(L);
    }
    claw_lua_hw_check_err(L, err, "mcpwm set_frequency stop");
    err = mcpwm_timer_set_period(ud->timer, period_ticks);
    claw_lua_hw_check_err(L, err, "mcpwm set_frequency");
    ud->config.frequency_hz = frequency_hz;
    ud->period_ticks = period_ticks;
    ud->dead_ticks = dead_ticks;
    if (restart) {
        err = lua_driver_mcpwm_start_output(L, ud, &stopped);
        if (stopped) {
            claw_lua_runtime_check_interrupt(L);
        }
        claw_lua_hw_check_err(L, err, "mcpwm set_frequency restart");
    }
    return 0;
}

static int lua_driver_mcpwm_get_channel_count(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    lua_pushinteger(L, ud->config.channel_count);
    return 1;
}

static int lua_driver_mcpwm_info(lua_State *L)
{
    lua_driver_mcpwm_ud_t *ud = lua_driver_mcpwm_get_ud(L, 1);
    lua_newtable(L);
    lua_pushinteger(L, ud->config.group_id);
    lua_setfield(L, -2, "group_id");
    lua_pushinteger(L, (lua_Integer)ud->config.resolution_hz);
    lua_setfield(L, -2, "resolution_hz");
    lua_pushinteger(L, (lua_Integer)ud->config.frequency_hz);
    lua_setfield(L, -2, "frequency_hz");
    lua_pushinteger(L, (lua_Integer)ud->period_ticks);
    lua_setfield(L, -2, "period_ticks");
    lua_pushstring(L, ud->config.count_mode == MCPWM_TIMER_COUNT_MODE_UP_DOWN ? "up_down" : "up");
    lua_setfield(L, -2, "count_mode");
    lua_pushboolean(L, ud->config.complementary);
    lua_setfield(L, -2, "complementary");
    lua_pushinteger(L, (lua_Integer)ud->config.dead_time_ns);
    lua_setfield(L, -2, "dead_time_ns");
    lua_pushinteger(L, ud->config.channel_count);
    lua_setfield(L, -2, "channel_count");
    lua_pushboolean(L, ud->running);
    lua_setfield(L, -2, "running");
    lua_pushinteger(L, ud->config.gpio[0]);
    lua_setfield(L, -2, "gpio");
    if (ud->config.channel_count > 1) {
        lua_pushinteger(L, ud->config.gpio[1]);
        lua_setfield(L, -2, "gpio_b");
    }
    return 1;
}

static int lua_driver_mcpwm_new(lua_State *L)
{
    lua_driver_mcpwm_config_t config = {0};
    lua_driver_mcpwm_parse_config(L, 1, &config);

    lua_driver_mcpwm_ud_t *ud =
        (lua_driver_mcpwm_ud_t *)lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_driver_mcpwm_ud_t) {
        .config = config,
    };

    /* Attach the finalizer before acquiring hardware resources. */
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_MCPWM_METATABLE, lua_driver_mcpwm_destroy);
    char key_a[CLAW_HW_KEY_SIZE], key_b[CLAW_HW_KEY_SIZE];
    const char *keys[] = {
        claw_hw_key_gpio(key_a, sizeof(key_a), config.gpio[0]),
        config.channel_count > 1 ? claw_hw_key_gpio(key_b, sizeof(key_b), config.gpio[1]) : NULL,
    };
    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, config.channel_count);
    if (err == ESP_OK) {
        err = lua_driver_mcpwm_create(ud);
    }
    if (err != ESP_OK) {
        (void)lua_driver_mcpwm_destroy(ud);
        claw_lua_hw_check_err(L, err, "mcpwm.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);

    return 1;
}

int luaopen_mcpwm(lua_State *L)
{
    static const luaL_Reg s_methods[] = {
        {"start", lua_driver_mcpwm_start},
        {"stop", lua_driver_mcpwm_stop},
        {"set_duty", lua_driver_mcpwm_set_duty},
        {"set_frequency", lua_driver_mcpwm_set_frequency},
        {"get_channel_count", lua_driver_mcpwm_get_channel_count},
        {"info", lua_driver_mcpwm_info},
        {"set_enabled", lua_driver_mcpwm_set_enabled},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_mcpwm_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_MCPWM_METATABLE, s_methods, NULL);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_mcpwm_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "mcpwm", luaopen_mcpwm, NULL, NULL);
}

#else

int luaopen_mcpwm(lua_State *L)
{
    return luaL_error(L, "mcpwm is not supported on this target");
}

esp_err_t lua_driver_mcpwm_register(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

#endif /* SOC_MCPWM_SUPPORTED */

CLAW_LUA_MODULE_DEFINE(lua_driver_mcpwm_desc, "mcpwm", lua_driver_mcpwm_register);
