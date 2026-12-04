/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_driver_touch.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_hw.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "touch_button_sensor.h"
#include "touch_sensor_lowlevel.h"
#if !CONFIG_IDF_TARGET_LINUX
#include "esp_board_device.h"
#if __has_include("hal/touch_sensor_periph.h")
#include "hal/touch_sensor_periph.h"
#else
#include "soc/touch_sensor_periph.h"
#endif
#endif

#define LUA_DRIVER_TOUCH_METATABLE        "touch.device"
#define LUA_DRIVER_TOUCH_DEFAULT_NAME     "touch_inputs"
#define LUA_DRIVER_TOUCH_MAX_NAME_LEN     64
#define LUA_DRIVER_TOUCH_MAX_KEYS         (SOC_TOUCH_MAX_CHAN_ID - SOC_TOUCH_MIN_CHAN_ID + 1)
#define LUA_DRIVER_TOUCH_PERMILLE         1000
/* touch_sensor_lowlevel aligns readings to about this count at start, so permille thresholds scale from it. */
#define LUA_DRIVER_TOUCH_REFERENCE_COUNT  5000
#define LUA_DRIVER_TOUCH_TASK_NAME        "lua_touch"
#define LUA_DRIVER_TOUCH_TASK_STACK       4096
#define LUA_DRIVER_TOUCH_TASK_PRIORITY    5

typedef struct {
    touch_button_handle_t sensor;
    SemaphoreHandle_t lock;      /* Serializes FSM processing, reads and the stop request */
    SemaphoreHandle_t task_done; /* Given by the event task right before it exits */
    TaskHandle_t task;
    bool stop;
    esp_err_t event_err;
    TickType_t period;
    uint32_t channel_id[LUA_DRIVER_TOUCH_MAX_KEYS];
    int gpio_num[LUA_DRIVER_TOUCH_MAX_KEYS];
    uint32_t threshold[LUA_DRIVER_TOUCH_MAX_KEYS];
    int key_count;
} lua_driver_touch_handle_t;

typedef struct {
    lua_driver_touch_handle_t *handle;
    claw_lua_hw_lease_t lease;
    bool closing;
    char device_name[LUA_DRIVER_TOUCH_MAX_NAME_LEN];
} lua_driver_touch_ud_t;

typedef struct {
    int gpio_num[LUA_DRIVER_TOUCH_MAX_KEYS];
    int threshold_milli;
    int key_count;
} lua_touch_resolved_cfg_t;

typedef struct {
    bool pressed;
    uint32_t raw;
    uint32_t delta;
} lua_touch_key_sample_t;

static const char *TAG = "lua_driver_touch";

static int lua_driver_touch_gpio_to_channel(int gpio_num)
{
    for (int channel = SOC_TOUCH_MIN_CHAN_ID; channel <= (int)SOC_TOUCH_MAX_CHAN_ID; ++channel) {
#if CONFIG_IDF_TARGET_LINUX
        /* The simulator models ESP32-S2/S3, where touch channel N is GPIO N. */
        if (channel == gpio_num) {
            return channel;
        }
#else
        /* Use the target's map instead of assuming GPIO and channel numbers match. */
        if (touch_sensor_channel_io_map[channel] == gpio_num) {
            return channel;
        }
#endif
    }
    return -1;
}

static lua_driver_touch_ud_t *lua_driver_touch_get_ud(lua_State *L, int idx)
{
    lua_driver_touch_ud_t *ud =
        (lua_driver_touch_ud_t *)luaL_checkudata(L, idx, LUA_DRIVER_TOUCH_METATABLE);
    if (!ud || !ud->handle || !ud->handle->sensor || ud->closing) {
        luaL_error(L, "touch: invalid or closed handle");
    }
    return ud;
}

static void lua_driver_touch_event_task(void *arg)
{
    lua_driver_touch_handle_t *handle = arg;

    for (;;) {
        xSemaphoreTake(handle->lock, portMAX_DELAY);
        if (handle->stop) {
            xSemaphoreGive(handle->lock);
            break;
        }
        handle->event_err = touch_button_sensor_handle_events(handle->sensor);
        bool failed = handle->event_err != ESP_OK;
        xSemaphoreGive(handle->lock);
        if (failed) {
            ESP_LOGE(TAG, "touch event processing failed: %s", esp_err_to_name(handle->event_err));
            break;
        }
        vTaskDelay(handle->period);
    }
    xSemaphoreGive(handle->task_done);
    vTaskDelete(NULL);
}

static esp_err_t lua_driver_touch_destroy_handle(lua_driver_touch_handle_t *handle)
{
    if (!handle) {
        return ESP_OK;
    }
    if (handle->task) {
        xSemaphoreTake(handle->lock, portMAX_DELAY);
        handle->stop = true;
        xSemaphoreGive(handle->lock);
        xSemaphoreTake(handle->task_done, portMAX_DELAY);
        handle->task = NULL;
    }
    if (handle->sensor) {
        ESP_RETURN_ON_ERROR(touch_button_sensor_delete(handle->sensor), TAG, "delete touch sensor failed");
        handle->sensor = NULL;
    }
    if (handle->task_done) {
        vSemaphoreDelete(handle->task_done);
        handle->task_done = NULL;
    }
    if (handle->lock) {
        vSemaphoreDelete(handle->lock);
        handle->lock = NULL;
    }
    free(handle);
    return ESP_OK;
}

/* On failure *out_handle keeps the partial handle so the caller's destroy path releases it. */
static esp_err_t lua_driver_touch_create_handle(const lua_touch_resolved_cfg_t *cfg,
                                                lua_driver_touch_handle_t **out_handle)
{
    lua_driver_touch_handle_t *handle = calloc(1, sizeof(lua_driver_touch_handle_t));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory for touch handle");
    *out_handle = handle;

    uint32_t threshold = (uint32_t)(LUA_DRIVER_TOUCH_REFERENCE_COUNT * cfg->threshold_milli / LUA_DRIVER_TOUCH_PERMILLE);
    handle->key_count = cfg->key_count;
    for (int i = 0; i < cfg->key_count; i++) {
        int channel = lua_driver_touch_gpio_to_channel(cfg->gpio_num[i]);
        ESP_RETURN_ON_FALSE(channel >= 0, ESP_ERR_INVALID_ARG, TAG, "GPIO%d is not a valid touch channel", cfg->gpio_num[i]);
        handle->channel_id[i] = (uint32_t)channel;
        handle->gpio_num[i] = cfg->gpio_num[i];
        handle->threshold[i] = threshold;
    }

    handle->lock = xSemaphoreCreateMutex();
    handle->task_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(handle->lock && handle->task_done, ESP_ERR_NO_MEM, TAG, "no memory for touch locks");

    touch_button_config_t sensor_cfg = {
        .channel_num = (uint32_t)cfg->key_count,
        .channel_list = handle->channel_id,
        .thresholds = handle->threshold,
    };
    ESP_RETURN_ON_ERROR(touch_button_sensor_create(&sensor_cfg, &handle->sensor, NULL, NULL), TAG, "create touch sensor failed");

    touch_lowlevel_info_t info = {0};
    ESP_RETURN_ON_ERROR(touch_sensor_lowlevel_get_info(&info), TAG, "get touch sample period failed");
    handle->period = pdMS_TO_TICKS(info.sample_period_ms) > 0 ? pdMS_TO_TICKS(info.sample_period_ms) : 1;

    ESP_RETURN_ON_FALSE(xTaskCreate(lua_driver_touch_event_task, LUA_DRIVER_TOUCH_TASK_NAME, LUA_DRIVER_TOUCH_TASK_STACK,
                                    handle, LUA_DRIVER_TOUCH_TASK_PRIORITY, &handle->task) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "create touch event task failed");

    ESP_LOGI(TAG, "Touch sensor initialized with %d channel(s), threshold=%d permille",
             cfg->key_count, cfg->threshold_milli);
    return ESP_OK;
}

static esp_err_t lua_driver_touch_read_one(lua_driver_touch_handle_t *handle, int index, lua_touch_key_sample_t *sample)
{
    uint32_t raw[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
    touch_state_t state = TOUCH_STATE_INACTIVE;
    uint32_t channel = handle->channel_id[index];

    xSemaphoreTake(handle->lock, portMAX_DELAY);
    esp_err_t err = handle->event_err;
    if (err == ESP_OK) {
        err = touch_button_sensor_get_state(handle->sensor, channel, &state);
    }
    if (err == ESP_OK) {
        err = touch_button_sensor_get_data(handle->sensor, channel, &sample->delta);
    }
    if (err == ESP_OK) {
        err = touch_sensor_lowlevel_get_data(channel, raw);
    }
    xSemaphoreGive(handle->lock);

    sample->pressed = state == TOUCH_STATE_ACTIVE;
    sample->raw = raw[0];
    return err;
}

static void lua_driver_touch_apply_lua_overrides(lua_State *L, int opts_idx,
                                                 lua_touch_resolved_cfg_t *cfg)
{
    if (opts_idx == 0 || lua_type(L, opts_idx) != LUA_TTABLE) {
        return;
    }

    lua_getfield(L, opts_idx, "gpios");
    if (!lua_isnil(L, -1)) {
        luaL_argcheck(L, lua_istable(L, -1), opts_idx, "gpios must be an array of GPIO numbers");

        size_t gpio_count = lua_rawlen(L, -1);
        luaL_argcheck(L, gpio_count > 0, opts_idx, "gpios must not be empty");
        luaL_argcheck(L, gpio_count <= LUA_DRIVER_TOUCH_MAX_KEYS, opts_idx, "too many touch GPIOs");

        cfg->key_count = 0;
        memset(cfg->gpio_num, 0, sizeof(cfg->gpio_num));

        for (size_t i = 0; i < gpio_count; i++) {
            lua_rawgeti(L, -1, (lua_Integer)i + 1);
            luaL_argcheck(L, lua_isnumber(L, -1), opts_idx, "gpios must contain GPIO numbers");

            lua_Number gpio_value = lua_tonumber(L, -1);
            int gpio_num = (int)gpio_value;
            luaL_argcheck(L, (lua_Number)gpio_num == gpio_value, opts_idx,
                          "gpios must contain integer GPIO numbers");
            luaL_argcheck(L, gpio_num >= 0, opts_idx, "gpios must contain non-negative GPIO numbers");

            for (int j = 0; j < cfg->key_count; j++) {
                luaL_argcheck(L, cfg->gpio_num[j] != gpio_num, opts_idx, "gpios must not contain duplicates");
            }

            cfg->gpio_num[cfg->key_count++] = gpio_num;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, opts_idx, "threshold_milli");
    if (lua_isnumber(L, -1)) {
        cfg->threshold_milli = (int)lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
}

static esp_err_t lua_driver_touch_destroy(lua_driver_touch_ud_t *ud)
{
    ud->closing = true;
    if (ud->handle) {
        ESP_RETURN_ON_ERROR(lua_driver_touch_destroy_handle(ud->handle), TAG, "close touch failed");
        ud->handle = NULL;
    }
    ESP_RETURN_ON_ERROR(claw_lua_hw_release(&ud->lease), TAG, "release touch claim failed");
    ud->device_name[0] = '\0';
    return ESP_OK;
}

static int lua_driver_touch_gc(lua_State *L)
{
    lua_driver_touch_ud_t *ud = luaL_testudata(L, 1, LUA_DRIVER_TOUCH_METATABLE);
    if (ud) {
        (void)lua_driver_touch_destroy(ud);
    }
    return 0;
}

static int lua_driver_touch_close(lua_State *L)
{
    lua_driver_touch_ud_t *ud = luaL_checkudata(L, 1, LUA_DRIVER_TOUCH_METATABLE);
    esp_err_t err = lua_driver_touch_destroy(ud);
    if (err != ESP_OK) {
        return luaL_error(L, "touch close failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static int lua_driver_touch_name(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    lua_pushstring(L, ud->device_name);
    return 1;
}

static void lua_driver_touch_push_key_table(lua_State *L, const lua_driver_touch_handle_t *handle, int index,
                                            const lua_touch_key_sample_t *sample)
{
    lua_newtable(L);
    lua_pushinteger(L, index + 1);
    lua_setfield(L, -2, "index");
    lua_pushinteger(L, handle->channel_id[index]);
    lua_setfield(L, -2, "channel");
    lua_pushinteger(L, handle->gpio_num[index]);
    lua_setfield(L, -2, "gpio");
    lua_pushboolean(L, sample->pressed);
    lua_setfield(L, -2, "pressed");
    lua_pushinteger(L, sample->raw);
    lua_setfield(L, -2, "raw");
    lua_pushinteger(L, sample->delta);
    lua_setfield(L, -2, "delta");
    lua_pushinteger(L, handle->threshold[index]);
    lua_setfield(L, -2, "threshold");
}

static int lua_driver_touch_read(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    int pressed_count = 0;

    lua_newtable(L);
    lua_newtable(L);

    for (int i = 0; i < ud->handle->key_count; i++) {
        lua_touch_key_sample_t sample = {0};
        esp_err_t err = lua_driver_touch_read_one(ud->handle, i, &sample);
        if (err != ESP_OK) {
            return luaL_error(L, "touch read failed: %s", esp_err_to_name(err));
        }
        if (sample.pressed) {
            pressed_count++;
        }

        lua_driver_touch_push_key_table(L, ud->handle, i, &sample);
        lua_rawseti(L, -2, i + 1);
    }

    lua_setfield(L, -2, "keys");
    lua_pushinteger(L, ud->handle->key_count);
    lua_setfield(L, -2, "count");
    lua_pushboolean(L, pressed_count > 0);
    lua_setfield(L, -2, "any_pressed");
    lua_pushinteger(L, pressed_count);
    lua_setfield(L, -2, "pressed_count");
    return 1;
}

static int lua_driver_touch_is_pressed(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    int index = (int)luaL_checkinteger(L, 2);
    lua_touch_key_sample_t sample = {0};

    luaL_argcheck(L, index >= 1 && index <= ud->handle->key_count, 2, "touch key index out of range");

    esp_err_t err = lua_driver_touch_read_one(ud->handle, index - 1, &sample);
    if (err != ESP_OK) {
        return luaL_error(L, "touch is_pressed failed: %s", esp_err_to_name(err));
    }

    lua_pushboolean(L, sample.pressed);
    return 1;
}

/* This layout is the touch_keys board YAML contract; verify before reading. */
typedef struct {
    const char *name;
    const char *type;
    const char *chip;
    int8_t key1_gpio_num;
    int8_t key2_gpio_num;
    int8_t threshold_milli;
} lua_touch_board_config_t;

static const lua_touch_board_config_t *lua_driver_touch_board_config(void)
{
#if CONFIG_IDF_TARGET_LINUX
    /* Linux builds have no board manager; callers pass gpios explicitly. */
    return NULL;
#else
    extern const esp_board_device_desc_t g_esp_board_devices[];
    for (const esp_board_device_desc_t *desc = g_esp_board_devices; desc && desc->name; desc = desc->next) {
        if (strcmp(desc->name, "touch_keys") == 0 && desc->cfg && desc->cfg_size == sizeof(lua_touch_board_config_t)) {
            const lua_touch_board_config_t *config = desc->cfg;
            if (config->type && strcmp(config->type, "custom") == 0 && config->chip && strcmp(config->chip, "esp32s3_touch") == 0) {
                return config;
            }
        }
    }
    return NULL;
#endif
}

static int lua_driver_touch_new(lua_State *L)
{
    const char *device_name = LUA_DRIVER_TOUCH_DEFAULT_NAME;
    int opts_idx = 0;

    if (lua_isstring(L, 1)) {
        device_name = lua_tostring(L, 1);
        if (lua_istable(L, 2)) {
            opts_idx = 2;
        }
    } else if (lua_istable(L, 1)) {
        opts_idx = 1;
        lua_getfield(L, 1, "device");
        if (lua_isstring(L, -1)) {
            device_name = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
    }

    if (strlen(device_name) >= LUA_DRIVER_TOUCH_MAX_NAME_LEN) {
        return luaL_error(L, "touch device name too long");
    }

    lua_touch_resolved_cfg_t cfg = {
        .threshold_milli = CONFIG_LUA_DRIVER_TOUCH_DEFAULT_THRESHOLD_MILLI,
    };

    const lua_touch_board_config_t *board = lua_driver_touch_board_config();
    if (board) {
        cfg.gpio_num[0] = board->key1_gpio_num;
        cfg.gpio_num[1] = board->key2_gpio_num;
        cfg.key_count = 2;
        cfg.threshold_milli = board->threshold_milli;
    }
    lua_driver_touch_apply_lua_overrides(L, opts_idx, &cfg);

    if (cfg.key_count <= 0) {
        return luaL_error(L, "touch.new: missing gpios; pass { gpios = { ... } }");
    }
    if (cfg.threshold_milli <= 0 || cfg.threshold_milli > LUA_DRIVER_TOUCH_PERMILLE) {
        return luaL_error(L, "touch.new: invalid threshold_milli=%d", cfg.threshold_milli);
    }

    lua_driver_touch_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    snprintf(ud->device_name, sizeof(ud->device_name), "%s", device_name);
    luaL_getmetatable(L, LUA_DRIVER_TOUCH_METATABLE);
    lua_setmetatable(L, -2);
    /* Keep variable-size resource lists off the task stack. */
    char (*key_buf)[CLAW_HW_KEY_SIZE] = lua_newuserdata(L, (size_t)cfg.key_count * sizeof(*key_buf));
    const char **keys = lua_newuserdata(L, (size_t)cfg.key_count * sizeof(*keys));
    for (int i = 0; i < cfg.key_count; ++i) {
        keys[i] = claw_hw_key_gpio(key_buf[i], sizeof(key_buf[i]), cfg.gpio_num[i]);
    }
    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, "lua/touch", keys, cfg.key_count);
    lua_pop(L, 2);
    if (err == ESP_OK) {
        err = lua_driver_touch_create_handle(&cfg, &ud->handle);
    }
    if (err != ESP_OK) {
        (void)lua_driver_touch_destroy(ud);
        return luaL_error(L, "touch.new failed: %s", esp_err_to_name(err));
    }
    return 1;
}

int luaopen_touch(lua_State *L)
{
    if (luaL_newmetatable(L, LUA_DRIVER_TOUCH_METATABLE)) {
        lua_pushcfunction(L, lua_driver_touch_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_driver_touch_read);
        lua_setfield(L, -2, "read");
        lua_pushcfunction(L, lua_driver_touch_is_pressed);
        lua_setfield(L, -2, "is_pressed");
        lua_pushcfunction(L, lua_driver_touch_name);
        lua_setfield(L, -2, "name");
        lua_pushcfunction(L, lua_driver_touch_close);
        lua_setfield(L, -2, "close");
    }
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, lua_driver_touch_new);
    lua_setfield(L, -2, "new");
    return 1;
}

esp_err_t lua_driver_touch_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "touch", luaopen_touch, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_driver_touch_desc, "touch", lua_driver_touch_register);
