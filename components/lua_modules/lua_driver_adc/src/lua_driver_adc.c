/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_adc.h"

#include <limits.h>
#include <stdbool.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_hw.h"
#include "claw_lua_wait.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#if SOC_ADC_SUPPORTED

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "hal/adc_types.h"

#define LUA_DRIVER_ADC_METATABLE "adc.channel"
#define LUA_DRIVER_ADC_DEFAULT_ATTEN ADC_ATTEN_DB_0
#define LUA_DRIVER_ADC_DEFAULT_BITWIDTH ADC_BITWIDTH_DEFAULT

#ifndef SOC_ADC_RTC_MAX_BITWIDTH
#define SOC_ADC_RTC_MAX_BITWIDTH SOC_ADC_DIGI_MAX_BITWIDTH
#endif
#ifndef SOC_ADC_RTC_MIN_BITWIDTH
#define SOC_ADC_RTC_MIN_BITWIDTH SOC_ADC_DIGI_MIN_BITWIDTH
#endif

static const char *TAG = "lua_adc";

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    adc_oneshot_unit_handle_t unit;
    adc_cali_handle_t cali;
    adc_cali_scheme_ver_t cali_scheme;
    esp_err_t cali_err;
    adc_unit_t unit_id;
    adc_channel_t channel;
    adc_atten_t atten;
    adc_bitwidth_t bitwidth;
    int gpio_num;
} lua_driver_adc_ud_t;

static adc_oneshot_unit_handle_t s_units[SOC_ADC_PERIPH_NUM];
static claw_lua_hw_lease_t s_unit_leases[SOC_ADC_PERIPH_NUM];
static int s_unit_refcount[SOC_ADC_PERIPH_NUM];
static bool s_active_gpios[SOC_GPIO_PIN_COUNT];
static claw_lua_hw_once_mutex_t s_units_lock;

static SemaphoreHandle_t lua_driver_adc_get_lock(void)
{
    return claw_lua_hw_once_mutex(&s_units_lock);
}

static esp_err_t lua_driver_adc_acquire_channel(lua_State *L, int gpio, adc_unit_t unit_id, adc_channel_t channel, adc_atten_t atten,
                                                adc_bitwidth_t bitwidth, adc_oneshot_unit_handle_t *out_unit)
{
    if ((unsigned)gpio >= SOC_GPIO_PIN_COUNT || (unsigned)unit_id >= SOC_ADC_PERIPH_NUM) {
        return ESP_ERR_INVALID_ARG;
    }

    SemaphoreHandle_t lock = lua_driver_adc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    if (s_active_gpios[gpio]) {
        xSemaphoreGive(lock);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = ESP_OK;
    bool unit_created = false;
    if (s_units[unit_id] != NULL && s_unit_leases[unit_id].registry != claw_lua_hw_get_registry(L)) {
        xSemaphoreGive(lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_units[unit_id] == NULL) {
        char key[CLAW_HW_KEY_SIZE];
        const char *unit_key = claw_hw_key_adc_unit(key, sizeof(key), unit_id);
        if (!unit_key) {
            xSemaphoreGive(lock);
            return ESP_ERR_INVALID_ARG;
        }
        const char *keys[] = { unit_key };
        err = claw_lua_hw_claim(L, &s_unit_leases[unit_id], NULL, keys, 1);
        if (err != ESP_OK) {
            xSemaphoreGive(lock);
            return err;
        }
        adc_oneshot_unit_init_cfg_t cfg = {
            .unit_id = unit_id,
        };
        err = adc_oneshot_new_unit(&cfg, &s_units[unit_id]);
        if (err != ESP_OK) {
            s_units[unit_id] = NULL;
            claw_lua_hw_release(&s_unit_leases[unit_id]);
            xSemaphoreGive(lock);
            return err;
        }
        unit_created = true;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = atten,
        .bitwidth = bitwidth,
    };
    err = adc_oneshot_config_channel(s_units[unit_id], channel, &chan_cfg);
    if (err != ESP_OK) {
        if (unit_created) {
            esp_err_t delete_err = adc_oneshot_del_unit(s_units[unit_id]);
            if (delete_err == ESP_OK) {
                s_units[unit_id] = NULL;
                claw_lua_hw_release(&s_unit_leases[unit_id]);
            } else {
                s_active_gpios[gpio] = true;
                s_unit_refcount[unit_id]++;
                *out_unit = s_units[unit_id];
                ESP_LOGE(TAG, "Failed to roll back ADC unit %d: %s", (int)unit_id + 1, esp_err_to_name(delete_err));
            }
        }
        xSemaphoreGive(lock);
        return err;
    }

    s_active_gpios[gpio] = true;
    s_unit_refcount[unit_id]++;
    *out_unit = s_units[unit_id];
    xSemaphoreGive(lock);
    return ESP_OK;
}

static esp_err_t lua_driver_adc_release_channel(int gpio, adc_unit_t unit_id)
{
    if ((unsigned)gpio >= SOC_GPIO_PIN_COUNT || (unsigned)unit_id >= SOC_ADC_PERIPH_NUM) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t lock = lua_driver_adc_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (s_active_gpios[gpio]) {
        if (s_unit_refcount[unit_id] == 1) {
            err = s_units[unit_id] ? adc_oneshot_del_unit(s_units[unit_id]) : ESP_OK;
            if (err == ESP_OK) {
                s_units[unit_id] = NULL;
                err = claw_lua_hw_release(&s_unit_leases[unit_id]);
            }
        }
        if (err == ESP_OK) {
            s_active_gpios[gpio] = false;
            s_unit_refcount[unit_id]--;
        }
    }
    xSemaphoreGive(lock);
    return err;
}

static esp_err_t lua_driver_adc_try_calibrate(lua_driver_adc_ud_t *ud)
{
    ud->cali = NULL;
    ud->cali_scheme = 0;

    adc_cali_scheme_ver_t scheme_mask = 0;
    esp_err_t err = adc_cali_check_scheme(&scheme_mask);
    if (err != ESP_OK) {
        return err;
    }
    err = ESP_ERR_NOT_SUPPORTED;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if ((scheme_mask & ADC_CALI_SCHEME_VER_CURVE_FITTING) != 0) {
        adc_cali_curve_fitting_config_t cfg = {
            .unit_id = ud->unit_id,
            .chan = ud->channel,
            .atten = ud->atten,
            .bitwidth = ud->bitwidth,
        };
        err = adc_cali_create_scheme_curve_fitting(&cfg, &ud->cali);
        if (err == ESP_OK) {
            ud->cali_scheme = ADC_CALI_SCHEME_VER_CURVE_FITTING;
            return ESP_OK;
        }
        ud->cali = NULL;
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if ((scheme_mask & ADC_CALI_SCHEME_VER_LINE_FITTING) != 0) {
        adc_cali_line_fitting_config_t cfg = {
            .unit_id = ud->unit_id,
            .atten = ud->atten,
            .bitwidth = ud->bitwidth,
        };
        err = adc_cali_create_scheme_line_fitting(&cfg, &ud->cali);
        if (err == ESP_OK) {
            ud->cali_scheme = ADC_CALI_SCHEME_VER_LINE_FITTING;
            return ESP_OK;
        }
        ud->cali = NULL;
    }
#endif
    return err;
}

static esp_err_t lua_driver_adc_release_cali(lua_driver_adc_ud_t *ud)
{
    if (ud->cali == NULL) {
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (ud->cali_scheme == ADC_CALI_SCHEME_VER_CURVE_FITTING) {
        err = adc_cali_delete_scheme_curve_fitting(ud->cali);
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (ud->cali_scheme == ADC_CALI_SCHEME_VER_LINE_FITTING) {
        err = adc_cali_delete_scheme_line_fitting(ud->cali);
    }
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to delete ADC calibration for GPIO %d: %s", ud->gpio_num, esp_err_to_name(err));
        return err;
    }
    ud->cali = NULL;
    ud->cali_scheme = 0;
    return ESP_OK;
}

static lua_driver_adc_ud_t *lua_driver_adc_get_ud(lua_State *L, int idx)
{
    lua_driver_adc_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_ADC_METATABLE);
    if (!ud->unit) {
        luaL_error(L, "adc.channel: closed handle");
    }
    return ud;
}

static void lua_driver_adc_parse_config(lua_State *L, adc_atten_t *atten, adc_bitwidth_t *bitwidth)
{
    static const char *const s_adc_opt_keys[] = { "atten", "bitwidth", NULL };
    lua_Integer atten_value = LUA_DRIVER_ADC_DEFAULT_ATTEN;
    lua_Integer bitwidth_value = LUA_DRIVER_ADC_DEFAULT_BITWIDTH;
    luaL_argcheck(L, lua_gettop(L) <= 2, 3, "unexpected argument");
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        claw_lua_hw_check_table_keys(L, 2, s_adc_opt_keys, "adc.new");
        atten_value = claw_lua_hw_opt_int_field(L, 2, "atten", atten_value, 0, SOC_ADC_ATTEN_NUM - 1);
        bitwidth_value = claw_lua_hw_opt_int_field(L, 2, "bitwidth", bitwidth_value, 0, SOC_ADC_RTC_MAX_BITWIDTH);
    }

    luaL_argcheck(L, bitwidth_value == ADC_BITWIDTH_DEFAULT ||
                  (bitwidth_value >= SOC_ADC_RTC_MIN_BITWIDTH && bitwidth_value <= SOC_ADC_RTC_MAX_BITWIDTH),
                  2, "bitwidth unsupported on this chip");
    *atten = (adc_atten_t)atten_value;
    *bitwidth = (adc_bitwidth_t)bitwidth_value;
}

static esp_err_t lua_driver_adc_close_ud(void *raw);

static int lua_driver_adc_new(lua_State *L)
{
    int gpio = (int)claw_lua_hw_check_int_range(L, 1, 0, SOC_GPIO_PIN_COUNT - 1, "adc gpio");
    adc_atten_t atten;
    adc_bitwidth_t bitwidth;
    lua_driver_adc_parse_config(L, &atten, &bitwidth);

    adc_unit_t unit_id;
    adc_channel_t channel;
    esp_err_t err = adc_oneshot_io_to_channel(gpio, &unit_id, &channel);
    claw_lua_hw_check_err(L, err, "adc pin");

    lua_driver_adc_ud_t *ud = (lua_driver_adc_ud_t *)lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    ud->unit_id = unit_id;
    ud->channel = channel;
    ud->atten = atten;
    ud->bitwidth = bitwidth;
    ud->gpio_num = gpio;
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_ADC_METATABLE, lua_driver_adc_close_ud);

    char key_buf[2][CLAW_HW_KEY_SIZE];
    const char *keys[] = {
        claw_hw_key_gpio(key_buf[0], sizeof(key_buf[0]), gpio),
        claw_hw_key_adc_channel(key_buf[1], sizeof(key_buf[1]), unit_id, channel),
    };
    if (!keys[0] || !keys[1]) {
        return luaL_error(L, "adc resource key formatting failed");
    }
    err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, 2);
    claw_lua_hw_check_err(L, err, "adc claim");
    err = lua_driver_adc_acquire_channel(L, gpio, unit_id, channel, atten, bitwidth, &ud->unit);
    if (err != ESP_OK) {
        (void)lua_driver_adc_close_ud(ud);
        claw_lua_hw_check_err(L, err, "adc.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);

    ud->cali_err = lua_driver_adc_try_calibrate(ud);
    if (ud->cali_err != ESP_OK) {
        // Raw reads remain available when calibration is unsupported.
        ESP_LOGW(TAG, "Calibration unavailable for GPIO %d: %s", gpio, esp_err_to_name(ud->cali_err));
    }

    return 1;
}

static int lua_driver_adc_read_raw(lua_State *L)
{
    lua_driver_adc_ud_t *ud = lua_driver_adc_get_ud(L, 1);
    int raw = 0;
    claw_lua_hw_check_err(L, adc_oneshot_read(ud->unit, ud->channel, &raw), "adc read");
    lua_pushinteger(L, raw);
    return 1;
}

static int lua_driver_adc_read_mv(lua_State *L)
{
    lua_driver_adc_ud_t *ud = lua_driver_adc_get_ud(L, 1);
    if (ud->cali == NULL) {
        return luaL_error(L, "adc calibration unavailable: %s", esp_err_to_name(ud->cali_err));
    }
    int raw = 0;
    claw_lua_hw_check_err(L, adc_oneshot_read(ud->unit, ud->channel, &raw), "adc read");
    int mv = 0;
    claw_lua_hw_check_err(L, adc_cali_chan_raw_to_voltage(ud->cali, ud->channel, raw, &mv), "adc cali");
    lua_pushinteger(L, mv);
    return 1;
}

static int lua_driver_adc_raw_to_mv(lua_State *L)
{
    lua_driver_adc_ud_t *ud = lua_driver_adc_get_ud(L, 1);
    if (ud->cali == NULL) {
        return luaL_error(L, "adc calibration unavailable: %s", esp_err_to_name(ud->cali_err));
    }
    lua_Integer raw = claw_lua_hw_check_int_range(L, 2, 0, INT32_MAX, "adc raw");
    int mv = 0;
    claw_lua_hw_check_err(L, adc_cali_chan_raw_to_voltage(ud->cali, ud->channel, (int)raw, &mv), "adc raw_to_mv");
    lua_pushinteger(L, mv);
    return 1;
}

static int lua_driver_adc_is_calibrated(lua_State *L)
{
    lua_driver_adc_ud_t *ud = lua_driver_adc_get_ud(L, 1);
    lua_pushboolean(L, ud->cali != NULL);
    return 1;
}

static int lua_driver_adc_get_config(lua_State *L)
{
    lua_driver_adc_ud_t *ud = lua_driver_adc_get_ud(L, 1);
    adc_bitwidth_t bitwidth = ud->bitwidth == ADC_BITWIDTH_DEFAULT ? SOC_ADC_RTC_MAX_BITWIDTH : ud->bitwidth;
    lua_newtable(L);
    lua_pushinteger(L, ud->gpio_num);
    lua_setfield(L, -2, "gpio");
    lua_pushinteger(L, (lua_Integer)ud->unit_id + 1);
    lua_setfield(L, -2, "unit");
    lua_pushinteger(L, (lua_Integer)ud->channel);
    lua_setfield(L, -2, "channel");
    lua_pushinteger(L, ud->atten);
    lua_setfield(L, -2, "atten");
    lua_pushinteger(L, bitwidth);
    lua_setfield(L, -2, "bitwidth");
    return 1;
}

static esp_err_t lua_driver_adc_close_ud(void *raw)
{
    lua_driver_adc_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = lua_driver_adc_release_cali(ud);
    if (ud->unit != NULL) {
        esp_err_t err = lua_driver_adc_release_channel(ud->gpio_num, ud->unit_id);
        if (err == ESP_OK) {
            ud->unit = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->unit == NULL) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static const luaL_Reg s_channel_methods[] = {
    {"read_raw", lua_driver_adc_read_raw},
    {"read_mv", lua_driver_adc_read_mv},
    {"raw_to_mv", lua_driver_adc_raw_to_mv},
    {"is_calibrated", lua_driver_adc_is_calibrated},
    {"get_config", lua_driver_adc_get_config},
    {"info", lua_driver_adc_get_config},
    {NULL, NULL},
};

static const luaL_Reg s_module_functions[] = {
    {"new", lua_driver_adc_new},
    {NULL, NULL},
};

static void lua_driver_adc_set_integer(lua_State *L, const char *name, lua_Integer value)
{
    lua_pushinteger(L, value);
    lua_setfield(L, -2, name);
}

int luaopen_adc(lua_State *L)
{
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_ADC_METATABLE, s_channel_methods, NULL);
    luaL_newlib(L, s_module_functions);
    lua_driver_adc_set_integer(L, "ATTEN_DB_0", ADC_ATTEN_DB_0);
    lua_driver_adc_set_integer(L, "ATTEN_DB_2_5", ADC_ATTEN_DB_2_5);
    lua_driver_adc_set_integer(L, "ATTEN_DB_6", ADC_ATTEN_DB_6);
    lua_driver_adc_set_integer(L, "ATTEN_DB_12", ADC_ATTEN_DB_12);
    lua_driver_adc_set_integer(L, "BITWIDTH_DEFAULT", ADC_BITWIDTH_DEFAULT);
#if SOC_ADC_RTC_MIN_BITWIDTH <= 9 && SOC_ADC_RTC_MAX_BITWIDTH >= 9
    lua_driver_adc_set_integer(L, "BITWIDTH_9", ADC_BITWIDTH_9);
#endif
#if SOC_ADC_RTC_MIN_BITWIDTH <= 10 && SOC_ADC_RTC_MAX_BITWIDTH >= 10
    lua_driver_adc_set_integer(L, "BITWIDTH_10", ADC_BITWIDTH_10);
#endif
#if SOC_ADC_RTC_MIN_BITWIDTH <= 11 && SOC_ADC_RTC_MAX_BITWIDTH >= 11
    lua_driver_adc_set_integer(L, "BITWIDTH_11", ADC_BITWIDTH_11);
#endif
#if SOC_ADC_RTC_MIN_BITWIDTH <= 12 && SOC_ADC_RTC_MAX_BITWIDTH >= 12
    lua_driver_adc_set_integer(L, "BITWIDTH_12", ADC_BITWIDTH_12);
#endif
#if SOC_ADC_RTC_MIN_BITWIDTH <= 13 && SOC_ADC_RTC_MAX_BITWIDTH >= 13
    lua_driver_adc_set_integer(L, "BITWIDTH_13", ADC_BITWIDTH_13);
#endif
    return 1;
}

esp_err_t lua_driver_adc_register(claw_lua_runtime_handle_t runtime)
{
    (void)lua_driver_adc_get_lock();
    return claw_lua_runtime_register_module(runtime, "adc", luaopen_adc, NULL, NULL);
}

#else

int luaopen_adc(lua_State *L)
{
    return luaL_error(L, "adc is not supported on this target");
}

esp_err_t lua_driver_adc_register(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

#endif /* SOC_ADC_SUPPORTED */

CLAW_LUA_MODULE_DEFINE(lua_driver_adc_desc, "adc", lua_driver_adc_register);
