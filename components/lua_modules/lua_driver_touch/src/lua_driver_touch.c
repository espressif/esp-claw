/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_driver_touch.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_TOUCH_SENSOR_SUPPORTED || CONFIG_IDF_TARGET_LINUX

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
#define LUA_DRIVER_TOUCH_EVENT_Q_SIZE     32
#define LUA_DRIVER_TOUCH_MAX_SAMPLE_CFG   SOC_TOUCH_SAMPLE_CFG_NUM

typedef struct {
    uint32_t index;
    uint32_t channel;
    int gpio;
    bool pressed;
} lua_touch_event_t;

typedef struct {
    touch_button_handle_t sensor;
    SemaphoreHandle_t lock;      /* Serializes FSM processing, reads and the stop request */
    SemaphoreHandle_t task_done; /* Given by the event task right before it exits */
    TaskHandle_t task;
    claw_lua_event_queue_handle_t event_queue;
    bool stop;
    bool task_exited;
    esp_err_t event_err;
    TickType_t period;
    uint32_t channel_id[LUA_DRIVER_TOUCH_MAX_KEYS];
    int gpio_num[LUA_DRIVER_TOUCH_MAX_KEYS];
    uint32_t threshold[LUA_DRIVER_TOUCH_MAX_KEYS];
    uint32_t threshold_milli[LUA_DRIVER_TOUCH_MAX_KEYS];
    uint32_t sample_period_ms;
    uint32_t sample_cfg_num;
    uint32_t debounce_active;
    uint32_t debounce_inactive;
    int key_count;
} lua_driver_touch_handle_t;

typedef struct {
    claw_lua_hw_handle_t base;
    lua_driver_touch_handle_t *handle;
    claw_lua_hw_lease_t lease;
    char device_name[LUA_DRIVER_TOUCH_MAX_NAME_LEN];
} lua_driver_touch_ud_t;

typedef struct {
    int gpio_num[LUA_DRIVER_TOUCH_MAX_KEYS];
    int threshold_milli;
    bool has_threshold_milli;
    bool has_thresholds;
    int thresholds_milli[LUA_DRIVER_TOUCH_MAX_KEYS];
    int thresholds_count;
    uint32_t sample_period_ms;
    uint32_t sample_cfg_num;
    uint32_t debounce_active;
    uint32_t debounce_inactive;
    int key_count;
} lua_touch_resolved_cfg_t;

typedef struct {
    bool pressed;
    uint32_t raw;
    uint32_t delta;
} lua_touch_key_sample_t;

static const char *TAG = "lua_driver_touch";
static claw_lua_hw_once_mutex_t s_touch_mutex;
static bool s_touch_active;

static SemaphoreHandle_t lua_driver_touch_get_mutex(void)
{
    return claw_lua_hw_once_mutex(&s_touch_mutex);
}

static bool lua_driver_touch_is_active(void)
{
    SemaphoreHandle_t mutex = lua_driver_touch_get_mutex();
    xSemaphoreTake(mutex, portMAX_DELAY);
    bool active = s_touch_active;
    xSemaphoreGive(mutex);
    return active;
}

static void lua_driver_touch_set_active(bool active)
{
    SemaphoreHandle_t mutex = lua_driver_touch_get_mutex();
    xSemaphoreTake(mutex, portMAX_DELAY);
    s_touch_active = active;
    xSemaphoreGive(mutex);
}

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
    lua_driver_touch_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_TOUCH_METATABLE);
    if (!ud->handle || !ud->handle->sensor) {
        luaL_error(L, "touch.device: closed handle");
    }
    return ud;
}

static void lua_driver_touch_cb(touch_button_handle_t sensor, uint32_t channel,
                                touch_state_t state, void *cb_arg)
{
    (void)sensor;
    lua_driver_touch_handle_t *handle = (lua_driver_touch_handle_t *)cb_arg;
    if (!handle || handle->stop || !handle->event_queue) {
        return;
    }
    for (int i = 0; i < handle->key_count; ++i) {
        if (handle->channel_id[i] == channel) {
            lua_touch_event_t evt = {
                .index = (uint32_t)(i + 1),
                .channel = channel,
                .gpio = handle->gpio_num[i],
                .pressed = (state == TOUCH_STATE_ACTIVE),
            };
            (void)claw_lua_event_queue_push(handle->event_queue, &evt);
            return;
        }
    }
}

static void lua_driver_touch_event_task(void *arg)
{
    lua_driver_touch_handle_t *handle = arg;

    for (;;) {
        xSemaphoreTake(handle->lock, portMAX_DELAY);
        if (handle->stop) {
            handle->task_exited = true;
            xSemaphoreGive(handle->lock);
            break;
        }
        handle->event_err = touch_button_sensor_handle_events(handle->sensor);
        bool failed = handle->event_err != ESP_OK;
        if (failed) {
            handle->task_exited = true;
        }
        xSemaphoreGive(handle->lock);
        if (failed) {
            ESP_LOGE(TAG, "touch event processing failed: %s", esp_err_to_name(handle->event_err));
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, handle->period);
    }
    xSemaphoreGive(handle->task_done);
    vTaskDelete(NULL);
}

static esp_err_t lua_driver_touch_destroy_handle(lua_driver_touch_handle_t *handle)
{
    if (!handle) {
        return ESP_OK;
    }
    esp_err_t first_err = ESP_OK;
    if (handle->task) {
        xSemaphoreTake(handle->lock, portMAX_DELAY);
        handle->stop = true;
        bool exited = handle->task_exited;
        if (!exited) {
            xTaskNotifyGive(handle->task);
        }
        xSemaphoreGive(handle->lock);
        xSemaphoreTake(handle->task_done, portMAX_DELAY);
        handle->task = NULL;
    }
    if (handle->sensor) {
        /* touch_button_sensor_delete() frees sensor memory even on error, so clear immediately. */
        first_err = touch_button_sensor_delete(handle->sensor);
        handle->sensor = NULL;
        lua_driver_touch_set_active(false);
        if (first_err != ESP_OK) {
            ESP_LOGE(TAG, "delete touch sensor failed: %s", esp_err_to_name(first_err));
        }
    }
    if (handle->event_queue) {
        claw_lua_event_queue_delete(handle->event_queue);
        handle->event_queue = NULL;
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
    return first_err;
}

/* On failure *out_handle keeps the partial handle so the caller's destroy path releases it. */
static esp_err_t lua_driver_touch_create_handle(const lua_touch_resolved_cfg_t *cfg,
                                                const int *channels,
                                                lua_driver_touch_handle_t **out_handle)
{
    SemaphoreHandle_t mutex = lua_driver_touch_get_mutex();
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (s_touch_active) {
        xSemaphoreGive(mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_touch_active = true;
    xSemaphoreGive(mutex);

    lua_driver_touch_handle_t *handle = calloc(1, sizeof(lua_driver_touch_handle_t));
    if (!handle) {
        lua_driver_touch_set_active(false);
        return ESP_ERR_NO_MEM;
    }
    *out_handle = handle;

    handle->key_count = cfg->key_count;
    handle->sample_period_ms = cfg->sample_period_ms;
    handle->sample_cfg_num = cfg->sample_cfg_num;
    handle->debounce_active = cfg->debounce_active;
    handle->debounce_inactive = cfg->debounce_inactive;
    for (int i = 0; i < cfg->key_count; i++) {
        int milli = cfg->has_thresholds ? cfg->thresholds_milli[i] : cfg->threshold_milli;
        handle->channel_id[i] = (uint32_t)channels[i];
        handle->gpio_num[i] = cfg->gpio_num[i];
        handle->threshold_milli[i] = (uint32_t)milli;
        handle->threshold[i] = (uint32_t)(LUA_DRIVER_TOUCH_REFERENCE_COUNT * milli / LUA_DRIVER_TOUCH_PERMILLE);
    }

    handle->lock = xSemaphoreCreateMutex();
    handle->task_done = xSemaphoreCreateBinary();
    if (!handle->lock || !handle->task_done) {
        lua_driver_touch_set_active(false);
        return ESP_ERR_NO_MEM;
    }

    const claw_lua_event_queue_config_t qcfg = {
        .capacity = LUA_DRIVER_TOUCH_EVENT_Q_SIZE,
        .item_size = sizeof(lua_touch_event_t),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        .kind = "touch.events",
    };
    esp_err_t err = claw_lua_event_queue_create(NULL, &qcfg, &handle->event_queue);
    if (err != ESP_OK) {
        lua_driver_touch_set_active(false);
        return err;
    }

    touch_button_config_t sensor_cfg = {
        .channel_num = (uint32_t)cfg->key_count,
        .channel_list = handle->channel_id,
        .thresholds = handle->threshold,
        .sample_period_ms = cfg->sample_period_ms,
        .sample_cfg_num = cfg->sample_cfg_num,
        .debounce_active = cfg->debounce_active,
        .debounce_inactive = cfg->debounce_inactive,
    };
    err = touch_button_sensor_create(&sensor_cfg, &handle->sensor, lua_driver_touch_cb, handle);
    if (err != ESP_OK) {
        handle->sensor = NULL;
        lua_driver_touch_set_active(false);
        return err;
    }

    touch_lowlevel_info_t info = {0};
    err = touch_sensor_lowlevel_get_info(&info);
    if (err != ESP_OK) {
        return err;
    }
    handle->sample_period_ms = info.sample_period_ms;
    handle->period = pdMS_TO_TICKS(info.sample_period_ms) > 0 ? pdMS_TO_TICKS(info.sample_period_ms) : 1;

    if (xTaskCreate(lua_driver_touch_event_task, LUA_DRIVER_TOUCH_TASK_NAME, LUA_DRIVER_TOUCH_TASK_STACK,
                    handle, LUA_DRIVER_TOUCH_TASK_PRIORITY, &handle->task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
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
    static const char *const s_touch_opt_keys[] = {
        "device",
        "gpios",
        "threshold_milli",
        "thresholds",
        "debounce_active",
        "debounce_inactive",
        "sample_period_ms",
        "sample_cfg_num",
        NULL
    };

    if (opts_idx == 0) {
        return;
    }

    claw_lua_hw_check_table_keys(L, opts_idx, s_touch_opt_keys, "touch.new");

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
            int isnum = 0;
            lua_Integer gpio_value = lua_tointegerx(L, -1, &isnum);
            luaL_argcheck(L, isnum && lua_isinteger(L, -1), opts_idx,
                          "gpios must contain integer GPIO numbers");
            luaL_argcheck(L, gpio_value >= 0, opts_idx, "gpios must contain non-negative GPIO numbers");
            int gpio_num = (int)gpio_value;

            for (int j = 0; j < cfg->key_count; j++) {
                luaL_argcheck(L, cfg->gpio_num[j] != gpio_num, opts_idx, "gpios must not contain duplicates");
            }

            cfg->gpio_num[cfg->key_count++] = gpio_num;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, opts_idx, "threshold_milli");
    if (!lua_isnil(L, -1)) {
        luaL_argcheck(L, lua_isinteger(L, -1), opts_idx, "threshold_milli must be an integer");
        cfg->has_threshold_milli = true;
        lua_Integer v = lua_tointeger(L, -1);
        cfg->threshold_milli = (v < INT_MIN || v > INT_MAX) ? -1 : (int)v;
    }
    lua_pop(L, 1);

    lua_getfield(L, opts_idx, "thresholds");
    if (!lua_isnil(L, -1)) {
        luaL_argcheck(L, lua_istable(L, -1), opts_idx, "thresholds must be an array of integers");
        size_t n = lua_rawlen(L, -1);
        luaL_argcheck(L, n > 0 && n <= LUA_DRIVER_TOUCH_MAX_KEYS, opts_idx, "invalid thresholds count");
        cfg->has_thresholds = true;
        cfg->thresholds_count = (int)n;
        for (size_t i = 0; i < n; i++) {
            lua_rawgeti(L, -1, (lua_Integer)i + 1);
            luaL_argcheck(L, lua_isinteger(L, -1), opts_idx, "thresholds must contain integers");
            lua_Integer v = lua_tointeger(L, -1);
            luaL_argcheck(L, v > 0 && v <= LUA_DRIVER_TOUCH_PERMILLE, opts_idx,
                          "thresholds must be in range 1-1000");
            cfg->thresholds_milli[i] = (int)v;
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    cfg->debounce_active = (uint32_t)claw_lua_hw_opt_int_field(L, opts_idx, "debounce_active", cfg->debounce_active, 0, 1000);
    cfg->debounce_inactive = (uint32_t)claw_lua_hw_opt_int_field(L, opts_idx, "debounce_inactive", cfg->debounce_inactive, 0, 1000);
    cfg->sample_period_ms = (uint32_t)claw_lua_hw_opt_int_field(L, opts_idx, "sample_period_ms", cfg->sample_period_ms, 0, 1000);
    cfg->sample_cfg_num = (uint32_t)claw_lua_hw_opt_int_field(L, opts_idx, "sample_cfg_num", cfg->sample_cfg_num, 0, LUA_DRIVER_TOUCH_MAX_SAMPLE_CFG);
}

static esp_err_t lua_driver_touch_destroy(void *raw)
{
    lua_driver_touch_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = ESP_OK;
    if (ud->handle) {
        first_err = lua_driver_touch_destroy_handle(ud->handle);
        ud->handle = NULL;
    }
    esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
    if (first_err == ESP_OK) {
        first_err = rel_err;
    }
    ud->device_name[0] = '\0';
    return first_err;
}

static int lua_driver_touch_name(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    lua_pushstring(L, ud->device_name);
    return 1;
}

static int lua_driver_touch_info(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    lua_newtable(L);
    lua_pushstring(L, ud->device_name);
    lua_setfield(L, -2, "device");
    lua_pushinteger(L, ud->handle->key_count);
    lua_setfield(L, -2, "count");
    lua_createtable(L, ud->handle->key_count, 0);
    for (int i = 0; i < ud->handle->key_count; ++i) {
        lua_pushinteger(L, ud->handle->gpio_num[i]);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "gpios");
    lua_createtable(L, ud->handle->key_count, 0);
    for (int i = 0; i < ud->handle->key_count; ++i) {
        lua_pushinteger(L, ud->handle->channel_id[i]);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "channels");
    lua_createtable(L, ud->handle->key_count, 0);
    for (int i = 0; i < ud->handle->key_count; ++i) {
        lua_pushinteger(L, (lua_Integer)ud->handle->threshold_milli[i]);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "thresholds");
    lua_pushinteger(L, (lua_Integer)ud->handle->sample_period_ms);
    lua_setfield(L, -2, "sample_period_ms");
    lua_pushinteger(L, (lua_Integer)ud->handle->debounce_active);
    lua_setfield(L, -2, "debounce_active");
    lua_pushinteger(L, (lua_Integer)ud->handle->debounce_inactive);
    lua_setfield(L, -2, "debounce_inactive");
    return 1;
}

static int lua_driver_touch_wait_event(lua_State *L)
{
    lua_driver_touch_ud_t *ud = lua_driver_touch_get_ud(L, 1);
    lua_touch_event_t evt = {0};
    if (!claw_lua_hw_wait_event(L, ud->handle->event_queue, 2, &evt)) {
        return 2;
    }

    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)evt.index);
    lua_setfield(L, -2, "index");
    lua_pushinteger(L, (lua_Integer)evt.channel);
    lua_setfield(L, -2, "channel");
    lua_pushinteger(L, evt.gpio);
    lua_setfield(L, -2, "gpio");
    lua_pushboolean(L, evt.pressed);
    lua_setfield(L, -2, "pressed");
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
        claw_lua_hw_check_err(L, err, "touch read");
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
    lua_Integer index = claw_lua_hw_check_int_range(L, 2, 1, ud->handle->key_count, "touch key index");
    lua_touch_key_sample_t sample = {0};

    esp_err_t err = lua_driver_touch_read_one(ud->handle, (int)index - 1, &sample);
    claw_lua_hw_check_err(L, err, "touch is_pressed");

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

#if !CONFIG_IDF_TARGET_LINUX
/* Weak empty fallback lets board-less chip test_apps link while strong gen_bmgr_codes overrides it. */
__attribute__((weak)) ESP_BOARD_TABLE_CONST esp_board_device_desc_t g_esp_board_devices[] = {{0}};
#endif

static const lua_touch_board_config_t *lua_driver_touch_board_config(void)
{
#if CONFIG_IDF_TARGET_LINUX
    /* Linux builds have no board manager; callers pass gpios explicitly. */
    return NULL;
#else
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
    char name_buf[LUA_DRIVER_TOUCH_MAX_NAME_LEN];
    const char *device_name = LUA_DRIVER_TOUCH_DEFAULT_NAME;
    int opts_idx = 0;

    if (lua_type(L, 1) == LUA_TSTRING) {
        device_name = lua_tostring(L, 1);
        if (!lua_isnoneornil(L, 2)) {
            luaL_checktype(L, 2, LUA_TTABLE);
            opts_idx = 2;
        }
        luaL_argcheck(L, lua_gettop(L) <= 2, 3, "unexpected argument");
    } else if (!lua_isnoneornil(L, 1)) {
        luaL_checktype(L, 1, LUA_TTABLE);
        opts_idx = 1;
        luaL_argcheck(L, lua_gettop(L) <= 1, 2, "unexpected argument");
        lua_getfield(L, 1, "device");
        if (!lua_isnil(L, -1)) {
            luaL_argcheck(L, lua_type(L, -1) == LUA_TSTRING, 1, "device must be a string");
            device_name = lua_tostring(L, -1);
        }
    }

    if (strlen(device_name) >= sizeof(name_buf)) {
        return luaL_error(L, "touch device name too long");
    }
    snprintf(name_buf, sizeof(name_buf), "%s", device_name);
    if (opts_idx == 1) {
        lua_pop(L, 1);
    }

    lua_touch_resolved_cfg_t cfg = {
        .threshold_milli = CONFIG_LUA_DRIVER_TOUCH_DEFAULT_THRESHOLD_MILLI,
    };

    const lua_touch_board_config_t *board = lua_driver_touch_board_config();
    if (board && board->key1_gpio_num >= 0 && board->key2_gpio_num >= 0) {
        cfg.gpio_num[0] = board->key1_gpio_num;
        cfg.gpio_num[1] = board->key2_gpio_num;
        cfg.key_count = 2;
        if ((uint8_t)board->threshold_milli > 0) {
            cfg.threshold_milli = (int)(uint8_t)board->threshold_milli;
        }
    }
    lua_driver_touch_apply_lua_overrides(L, opts_idx, &cfg);

    if (cfg.key_count <= 0) {
        return luaL_error(L, "touch.new: missing gpios; pass { gpios = { ... } }");
    }
    if (cfg.threshold_milli <= 0 || cfg.threshold_milli > LUA_DRIVER_TOUCH_PERMILLE) {
        return luaL_error(L, "touch.new: invalid threshold_milli=%d", cfg.threshold_milli);
    }
    if (cfg.has_threshold_milli && cfg.has_thresholds) {
        return luaL_error(L, "touch.new: threshold_milli and thresholds are mutually exclusive");
    }
    if (cfg.has_thresholds && cfg.thresholds_count != cfg.key_count) {
        return luaL_error(L, "touch.new: thresholds length (%d) must match gpios length (%d)",
                          cfg.thresholds_count, cfg.key_count);
    }

    int channels[LUA_DRIVER_TOUCH_MAX_KEYS] = {0};
    for (int i = 0; i < cfg.key_count; ++i) {
        channels[i] = lua_driver_touch_gpio_to_channel(cfg.gpio_num[i]);
        if (channels[i] < 0) {
            return luaL_error(L, "touch.new failed: %s (GPIO%d is not a valid touch channel)",
                              esp_err_to_name(ESP_ERR_INVALID_ARG), cfg.gpio_num[i]);
        }
    }

    lua_driver_touch_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    snprintf(ud->device_name, sizeof(ud->device_name), "%s", name_buf);
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_TOUCH_METATABLE, lua_driver_touch_destroy);
    /* Keep variable-size resource lists off the task stack: touch_ctrl + gpios. */
    size_t claim_count = (size_t)cfg.key_count + 1;
    char (*key_buf)[CLAW_HW_KEY_SIZE] = lua_newuserdata(L, claim_count * sizeof(*key_buf));
    const char **keys = lua_newuserdata(L, claim_count * sizeof(*keys));
    keys[0] = claw_hw_key_touch_ctrl(key_buf[0], sizeof(key_buf[0]));
    for (int i = 0; i < cfg.key_count; ++i) {
        keys[i + 1] = claw_hw_key_gpio(key_buf[i + 1], sizeof(key_buf[i + 1]), cfg.gpio_num[i]);
    }
    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, claim_count);
    lua_pop(L, 2);
    if (err == CLAW_HW_ERR_CONFLICT && lua_driver_touch_is_active()) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        err = lua_driver_touch_create_handle(&cfg, channels, &ud->handle);
    }
    if (err != ESP_OK) {
        (void)lua_driver_touch_destroy(ud);
        claw_lua_hw_check_err(L, err, "touch.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);
    return 1;
}

static bool lua_driver_touch_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_driver_touch_ud_t *ud =
        (lua_driver_touch_ud_t *)luaL_testudata(L, index, LUA_DRIVER_TOUCH_METATABLE);
    if (!ud || !ud->handle || !ud->handle->sensor || ud->base.closing || !ud->handle->event_queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->handle->event_queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_touch_wait_adapter = {
    .get_source = lua_driver_touch_get_source,
};

int luaopen_touch(lua_State *L)
{
    static const luaL_Reg s_methods[] = {
        {"read", lua_driver_touch_read},
        {"is_pressed", lua_driver_touch_is_pressed},
        {"wait_event", lua_driver_touch_wait_event},
        {"name", lua_driver_touch_name},
        {"info", lua_driver_touch_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_touch_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_TOUCH_METATABLE, s_methods, &s_touch_wait_adapter);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_touch_register(claw_lua_runtime_handle_t runtime)
{
    (void)lua_driver_touch_get_mutex();
    return claw_lua_runtime_register_module(runtime, "touch", luaopen_touch, NULL, NULL);
}

#else

int luaopen_touch(lua_State *L)
{
    return luaL_error(L, "touch is not supported on this target");
}

esp_err_t lua_driver_touch_register(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

#endif /* SOC_TOUCH_SENSOR_SUPPORTED || CONFIG_IDF_TARGET_LINUX */

CLAW_LUA_MODULE_DEFINE(lua_driver_touch_desc, "touch", lua_driver_touch_register);
