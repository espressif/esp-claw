/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_ledc.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_LEDC_SUPPORTED

#include "driver/ledc.h"

#define LUA_DRIVER_LEDC_METATABLE             "ledc"
#define LUA_DRIVER_LEDC_DEFAULT_DUTY_PERCENT  50.0
#define LUA_DRIVER_LEDC_MIN_DUTY_RES_BITS     1
#define LUA_DRIVER_LEDC_AUTO_MAX_DUTY_RES_BITS 14
#define LUA_DRIVER_LEDC_MAX_DUTY_RES_BITS     SOC_LEDC_TIMER_BIT_WIDTH
#define LUA_DRIVER_LEDC_APB_FREQ_HZ           80000000U

static claw_lua_hw_once_mutex_t s_ledc_lock;

static SemaphoreHandle_t lua_driver_ledc_get_lock(void)
{
    return claw_lua_hw_once_mutex(&s_ledc_lock);
}

typedef struct {
    bool in_use;
    bool ready;
    claw_lua_hw_lease_t lease;
    ledc_mode_t speed_mode;
    ledc_timer_t timer_num;
    ledc_timer_bit_t duty_resolution;
    uint32_t frequency_hz;
    uint32_t refcount;
} lua_driver_ledc_timer_slot_t;

typedef struct {
    claw_lua_hw_handle_t base;
    int gpio;
    claw_lua_hw_lease_t lease;
    ledc_mode_t speed_mode;
    ledc_channel_t channel;
    ledc_timer_t timer_num;
    ledc_timer_bit_t duty_resolution;
    uint32_t frequency_hz;
    double duty_percent;
    int hpoint;
    bool output_invert;
    bool running;
    bool allocated;
    bool channel_configured;
} lua_driver_ledc_ud_t;

static lua_driver_ledc_ud_t *lua_driver_ledc_get_ud(lua_State *L, int idx);

static lua_driver_ledc_timer_slot_t s_timer_slots[LEDC_TIMER_MAX];

static lua_driver_ledc_ud_t *lua_driver_ledc_get_ud(lua_State *L, int idx)
{
    lua_driver_ledc_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_LEDC_METATABLE);
    if (!ud->allocated) {
        luaL_error(L, "ledc: closed handle");
    }
    return ud;
}

static uint32_t lua_driver_ledc_calc_raw_duty(ledc_timer_bit_t duty_resolution,
                                              double duty_percent)
{
    /* Avoid 2^res at SOC_LEDC_TIMER_BIT_WIDTH due to ESP32-S3/C3 hardware counter wrap errata. */
    const uint32_t max_duty = ((uint32_t)duty_resolution < SOC_LEDC_TIMER_BIT_WIDTH)
                              ? (1U << (uint32_t)duty_resolution)
                              : ((1U << (uint32_t)duty_resolution) - 1U);
    double clamped = duty_percent;

    if (clamped < 0.0) {
        clamped = 0.0;
    } else if (clamped > 100.0) {
        clamped = 100.0;
    }

    return (uint32_t)(((double)max_duty * clamped / 100.0) + 0.5);
}

static bool lua_driver_ledc_timer_slot_matches(const lua_driver_ledc_timer_slot_t *slot,
                                               ledc_mode_t speed_mode,
                                               ledc_timer_bit_t duty_resolution,
                                               uint32_t frequency_hz)
{
    return slot->in_use && slot->ready &&
           slot->speed_mode == speed_mode &&
           slot->duty_resolution == duty_resolution &&
           slot->frequency_hz == frequency_hz;
}

static esp_err_t lua_driver_ledc_acquire_timer(lua_State *L, lua_driver_ledc_ud_t *ud)
{
    esp_err_t err = ESP_ERR_NOT_FOUND;
    SemaphoreHandle_t lock = lua_driver_ledc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < LEDC_TIMER_MAX; ++i) {
        lua_driver_ledc_timer_slot_t *slot = &s_timer_slots[i];
        if (lua_driver_ledc_timer_slot_matches(slot, ud->speed_mode, ud->duty_resolution, ud->frequency_hz) &&
                slot->lease.registry == claw_lua_hw_get_registry(L)) {
            slot->refcount++;
            ud->timer_num = i;
            ud->allocated = true;
            xSemaphoreGive(lock);
            return ESP_OK;
        }
    }
    for (int i = 0; i < LEDC_TIMER_MAX; ++i) {
        lua_driver_ledc_timer_slot_t *slot = &s_timer_slots[i];
        if (slot->in_use) {
            continue;
        }
        char key[CLAW_HW_KEY_SIZE];
        const char *keys[] = { claw_hw_key_ledc_timer(key, sizeof(key), ud->speed_mode, i) };
        err = claw_lua_hw_claim(L, &slot->lease, NULL, keys, 1);
        if (err != ESP_OK) {
            continue;
        }
        slot->in_use = true;
        slot->speed_mode = ud->speed_mode;
        slot->timer_num = i;
        slot->duty_resolution = ud->duty_resolution;
        slot->frequency_hz = ud->frequency_hz;
        slot->refcount = 1;
        ud->timer_num = i;
        ledc_timer_config_t cfg = {
            .speed_mode = ud->speed_mode, .duty_resolution = ud->duty_resolution,
            .timer_num = i, .freq_hz = ud->frequency_hz,
#if CONFIG_IDF_TARGET_ESP32P4
            /* Work around P4 LEDC_GAMMA_RAM store access fault when LEDC_AUTO_CLK picks XTAL. */
            .clk_cfg = LEDC_USE_PLL_DIV_CLK,
#else
            .clk_cfg = LEDC_AUTO_CLK,
#endif
        };
        err = ledc_timer_config(&cfg);
        slot->ready = err == ESP_OK;
        ud->allocated = true;
        xSemaphoreGive(lock);
        return err;
    }
    xSemaphoreGive(lock);
    return err;
}

static esp_err_t lua_driver_ledc_release_timer(ledc_timer_t timer_num)
{
    esp_err_t first_err = ESP_OK;
    SemaphoreHandle_t lock = lua_driver_ledc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    lua_driver_ledc_timer_slot_t *slot = &s_timer_slots[timer_num];
    if (slot->refcount == 1) {
        if (slot->ready) {
            esp_err_t err = ledc_timer_pause(slot->speed_mode, timer_num);
            if (err != ESP_OK) {
                first_err = err;
            }
            ledc_timer_config_t deconf = {
                .speed_mode = slot->speed_mode,
                .timer_num = timer_num,
                .deconfigure = true,
            };
            err = ledc_timer_config(&deconf);
            if (err != ESP_OK && first_err == ESP_OK) {
                first_err = err;
            }
        }
        esp_err_t rel_err = claw_lua_hw_release(&slot->lease);
        if (rel_err != ESP_OK && first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    if (slot->refcount > 0 && --slot->refcount == 0) {
        memset(slot, 0, sizeof(*slot));
    }
    xSemaphoreGive(lock);
    return first_err;
}

static esp_err_t lua_driver_ledc_apply_duty(lua_driver_ledc_ud_t *ud)
{
    const uint32_t raw_duty = lua_driver_ledc_calc_raw_duty(ud->duty_resolution, ud->duty_percent);
    esp_err_t err = ledc_set_duty_with_hpoint(ud->speed_mode, ud->channel, raw_duty, (uint32_t)ud->hpoint);
    if (err == ESP_OK) {
        err = ledc_update_duty(ud->speed_mode, ud->channel);
    }
    return err;
}

static esp_err_t lua_driver_ledc_destroy(void *raw)
{
    lua_driver_ledc_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = ESP_OK;
    if (ud->channel_configured) {
        esp_err_t err = ledc_stop(ud->speed_mode, ud->channel, 0);
        if (err != ESP_OK) {
            first_err = err;
        }
        ledc_channel_config_t deconf = {
            .speed_mode = ud->speed_mode,
            .channel = ud->channel,
            .deconfigure = true,
        };
        err = ledc_channel_config(&deconf);
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
        }
        ud->channel_configured = false;
        ud->running = false;
    }
    if (ud->allocated) {
        esp_err_t err = lua_driver_ledc_release_timer(ud->timer_num);
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
        }
        ud->allocated = false;
    }
    esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
    if (rel_err != ESP_OK && first_err == ESP_OK) {
        first_err = rel_err;
    }
    return first_err;
}

static void lua_driver_ledc_parse_config(lua_State *L, int idx, lua_driver_ledc_ud_t *config)
{
    static const char *const s_ledc_opt_keys[] = {
        "gpio",
        "frequency_hz",
        "duty_percent",
        "duty_resolution_bits",
        "output_invert",
        "hpoint",
        NULL
    };

    luaL_checktype(L, idx, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, idx, s_ledc_opt_keys, "ledc.new");

    *config = (lua_driver_ledc_ud_t) {
        .gpio = -1,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_percent = LUA_DRIVER_LEDC_DEFAULT_DUTY_PERCENT,
    };

    lua_Integer gpio = claw_lua_hw_opt_int_field(L, idx, "gpio", -1, 0, SOC_GPIO_PIN_COUNT - 1);
    if (gpio < 0 || !GPIO_IS_VALID_OUTPUT_GPIO((int)gpio)) {
        luaL_error(L, "ledc.new: invalid output gpio");
    }
    config->gpio = (int)gpio;

    lua_Integer frequency_hz = claw_lua_hw_opt_int_field(L, idx, "frequency_hz", -1, 1, INT32_MAX);
    if (frequency_hz <= 0) {
        luaL_error(L, "ledc.new: frequency_hz is required");
    }
    config->frequency_hz = (uint32_t)frequency_hz;

    config->duty_percent = claw_lua_hw_opt_finite_range(
                               L, idx, "duty_percent", LUA_DRIVER_LEDC_DEFAULT_DUTY_PERCENT, 0.0, 100.0);
    lua_Integer duty_resolution_bits = claw_lua_hw_opt_int_field(
                                           L, idx, "duty_resolution_bits", 0,
                                           LUA_DRIVER_LEDC_MIN_DUTY_RES_BITS, LUA_DRIVER_LEDC_MAX_DUTY_RES_BITS);
    config->output_invert = claw_lua_hw_opt_bool_field(L, idx, "output_invert", false);

    if (duty_resolution_bits == 0) {
        uint32_t auto_cap = LUA_DRIVER_LEDC_AUTO_MAX_DUTY_RES_BITS < LUA_DRIVER_LEDC_MAX_DUTY_RES_BITS
                            ? LUA_DRIVER_LEDC_AUTO_MAX_DUTY_RES_BITS
                            : LUA_DRIVER_LEDC_MAX_DUTY_RES_BITS;
        // Guard against div == 0 inside IDF ledc_find_suitable_duty_resolution() -> ilog2(0) assert.
        uint32_t max_auto_freq = LUA_DRIVER_LEDC_APB_FREQ_HZ >> LUA_DRIVER_LEDC_MIN_DUTY_RES_BITS;
        uint32_t auto_res = (config->frequency_hz <= max_auto_freq)
                            ? ledc_find_suitable_duty_resolution(LUA_DRIVER_LEDC_APB_FREQ_HZ, config->frequency_hz)
                            : 0;
        if (auto_res < LUA_DRIVER_LEDC_MIN_DUTY_RES_BITS) {
            luaL_error(L, "ledc.new: no suitable duty_resolution for frequency_hz=%I",
                       (lua_Integer)config->frequency_hz);
        }
        if (auto_res > auto_cap) {
            auto_res = auto_cap;
        }
        duty_resolution_bits = (lua_Integer)auto_res;
    }

    config->duty_resolution = (ledc_timer_bit_t)duty_resolution_bits;

    lua_Integer max_hpoint = ((lua_Integer)1 << config->duty_resolution) - 1;
    config->hpoint = (int)claw_lua_hw_opt_int_field(L, idx, "hpoint", 0, 0, max_hpoint);
}

static esp_err_t lua_driver_ledc_create(lua_State *L, lua_driver_ledc_ud_t *ud)
{
    char key_buf[2][CLAW_HW_KEY_SIZE];
    const char *keys[] = { claw_hw_key_gpio(key_buf[0], sizeof(key_buf[0]), ud->gpio), NULL };
    claw_hw_registry_handle_t reg = claw_lua_hw_get_registry(L);
    if (!reg || !keys[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_hw_entry_t gpio_entry;
    size_t gpio_count = 0;
    esp_err_t err = claw_hw_registry_query(reg, keys[0], &gpio_entry, 1, &gpio_count);
    if (err != ESP_OK) {
        return err;
    }
    if (gpio_entry.policy == CLAW_HW_EXCLUSIVE && gpio_entry.users > 0) {
        return CLAW_HW_ERR_CONFLICT;
    }

    err = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < LEDC_CHANNEL_MAX; ++i) {
        keys[1] = claw_hw_key_ledc_channel(key_buf[1], sizeof(key_buf[1]), ud->speed_mode, i);
        err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, 2);
        if (err == ESP_OK) {
            ud->channel = i;
            break;
        }
    }
    if (err != ESP_OK) {
        return err;
    }
    err = lua_driver_ledc_acquire_timer(L, ud);
    if (err != ESP_OK) {
        (void)lua_driver_ledc_destroy(ud);
        return err;
    }
    ledc_channel_config_t cfg = {
        .gpio_num = ud->gpio,
        .speed_mode = ud->speed_mode,
        .channel = ud->channel,
        .timer_sel = ud->timer_num,
        .duty = 0,
        .hpoint = ud->hpoint,
        .flags.output_invert = ud->output_invert ? 1U : 0U,
    };
    err = ledc_channel_config(&cfg);
    if (err != ESP_OK) {
        (void)lua_driver_ledc_destroy(ud);
    } else {
        ud->channel_configured = true;
    }
    return err;
}

static int lua_driver_ledc_start(lua_State *L)
{
    lua_driver_ledc_ud_t *ud = lua_driver_ledc_get_ud(L, 1);

    if (!ud->running) {
        esp_err_t err = lua_driver_ledc_apply_duty(ud);
        claw_lua_hw_check_err(L, err, "ledc start");
        ud->running = true;
    }
    return 0;
}

static int lua_driver_ledc_stop(lua_State *L)
{
    lua_driver_ledc_ud_t *ud = lua_driver_ledc_get_ud(L, 1);
    lua_Integer idle_level = lua_isnoneornil(L, 2)
                             ? 0
                             : claw_lua_hw_check_int_range(L, 2, 0, 1, "ledc idle_level");
    if (ud->running || !lua_isnoneornil(L, 2)) {
        esp_err_t err = ledc_stop(ud->speed_mode, ud->channel, (uint32_t)idle_level);
        claw_lua_hw_check_err(L, err, "ledc stop");
        ud->running = false;
    }
    return 0;
}

static int lua_driver_ledc_set_duty(lua_State *L)
{
    lua_driver_ledc_ud_t *ud = lua_driver_ledc_get_ud(L, 1);
    const double duty_percent = claw_lua_hw_check_finite_range(L, 2, 0.0, 100.0, "duty_percent");

    ud->duty_percent = duty_percent;
    if (ud->running) {
        esp_err_t err = lua_driver_ledc_apply_duty(ud);
        claw_lua_hw_check_err(L, err, "ledc set_duty");
    }
    return 0;
}

static int lua_driver_ledc_set_frequency(lua_State *L)
{
    lua_driver_ledc_ud_t *ud = lua_driver_ledc_get_ud(L, 1);
    lua_Integer frequency = claw_lua_hw_check_int_range(L, 2, 1, INT32_MAX, "frequency");
    SemaphoreHandle_t lock = lua_driver_ledc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    lua_driver_ledc_timer_slot_t *slot = &s_timer_slots[ud->timer_num];
    if (slot->refcount != 1) {
        xSemaphoreGive(lock);
        return luaL_error(L, "ledc timer is shared; cannot change its frequency");
    }
    esp_err_t err = ledc_set_freq(ud->speed_mode, ud->timer_num, frequency);
    if (err == ESP_OK) {
        ud->frequency_hz = slot->frequency_hz = frequency;
    }
    xSemaphoreGive(lock);
    claw_lua_hw_check_err(L, err, "ledc set_frequency");
    return 0;
}

static int lua_driver_ledc_get_info(lua_State *L)
{
    lua_driver_ledc_ud_t *ud = lua_driver_ledc_get_ud(L, 1);
    SemaphoreHandle_t lock = lua_driver_ledc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    uint32_t frequency = ledc_get_freq(ud->speed_mode, ud->timer_num);
    uint32_t duty = ledc_get_duty(ud->speed_mode, ud->channel);
    uint32_t refcount = s_timer_slots[ud->timer_num].refcount;
    xSemaphoreGive(lock);
    if (frequency == 0 || duty == UINT32_MAX) {
        return luaL_error(L, "ledc get_info failed: cannot read hardware state");
    }

    /* Lua allocations may run finalizers that acquire the same lock. */
    lua_createtable(L, 0, 9);
    lua_pushinteger(L, ud->gpio);
    lua_setfield(L, -2, "gpio");
    lua_pushinteger(L, ud->channel);
    lua_setfield(L, -2, "channel");
    lua_pushinteger(L, ud->timer_num);
    lua_setfield(L, -2, "timer");
    lua_pushinteger(L, frequency);
    lua_setfield(L, -2, "frequency");
    lua_pushinteger(L, ud->duty_resolution);
    lua_setfield(L, -2, "resolution");
    lua_pushinteger(L, duty);
    lua_setfield(L, -2, "duty");
    lua_pushinteger(L, ud->hpoint);
    lua_setfield(L, -2, "hpoint");
    lua_pushboolean(L, ud->output_invert);
    lua_setfield(L, -2, "output_invert");
    lua_pushinteger(L, refcount);
    lua_setfield(L, -2, "timer_ref_count");
    return 1;
}

static int lua_driver_ledc_new(lua_State *L)
{
    lua_driver_ledc_ud_t config = {0};
    lua_driver_ledc_parse_config(L, 1, &config);

    lua_driver_ledc_ud_t *ud =
        (lua_driver_ledc_ud_t *)lua_newuserdata(L, sizeof(*ud));
    *ud = config;
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_LEDC_METATABLE, lua_driver_ledc_destroy);

    esp_err_t err = lua_driver_ledc_create(L, ud);
    if (err != ESP_OK) {
        (void)lua_driver_ledc_destroy(ud);
        claw_lua_hw_check_err(L, err, "ledc.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);

    return 1;
}

int luaopen_ledc(lua_State *L)
{
    static const luaL_Reg s_methods[] = {
        {"start", lua_driver_ledc_start},
        {"stop", lua_driver_ledc_stop},
        {"set_duty", lua_driver_ledc_set_duty},
        {"set_frequency", lua_driver_ledc_set_frequency},
        {"get_info", lua_driver_ledc_get_info},
        {"info", lua_driver_ledc_get_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_ledc_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_LEDC_METATABLE, s_methods, NULL);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_ledc_register(claw_lua_runtime_handle_t runtime)
{
    (void)lua_driver_ledc_get_lock();
    return claw_lua_runtime_register_module(runtime, "ledc", luaopen_ledc, NULL, NULL);
}

#else

int luaopen_ledc(lua_State *L)
{
    return luaL_error(L, "ledc is not supported on this target");
}

esp_err_t lua_driver_ledc_register(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

#endif /* SOC_LEDC_SUPPORTED */

CLAW_LUA_MODULE_DEFINE(lua_driver_ledc_desc, "ledc", lua_driver_ledc_register);
