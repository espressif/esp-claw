/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "iot_button.h"
#include "lua.h"
#include "claw_lua_hw.h"
#include "claw_lua_wait.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_BUTTON_ID_SIZE            48
#define CLAW_BUTTON_NAME_SIZE          48
#define CLAW_BUTTON_GROUP_SIZE         48
#define CLAW_BUTTON_MAX_TIERS          4
#define CLAW_BUTTON_MAX_CLICKS         4
#define CLAW_BUTTON_MAX_CB_SLOTS       16
#define CLAW_BUTTON_DEFAULT_SHORT_MS   180
#define CLAW_BUTTON_DEFAULT_LONG_MS    1500
#define CLAW_BUTTON_MIN_QUEUE_SIZE     4
#define CLAW_BUTTON_MAX_QUEUE_SIZE     64

#define CLAW_BUTTON_EVENT_MASK_ALL     ((1U << BUTTON_EVENT_MAX) - 1U)
#define CLAW_BUTTON_EVENT_MASK_DEFAULT_WAIT \
    ((1U << BUTTON_SINGLE_CLICK) | (1U << BUTTON_DOUBLE_CLICK) | \
     (1U << BUTTON_MULTIPLE_CLICK) | (1U << BUTTON_LONG_PRESS_START))

typedef enum {
    CLAW_BUTTON_KIND_BOARD = 0,
    CLAW_BUTTON_KIND_GPIO,
    CLAW_BUTTON_KIND_ADC,
    CLAW_BUTTON_KIND_MATRIX,
    CLAW_BUTTON_KIND_MOCK,
} claw_button_kind_t;

typedef struct {
    char id[CLAW_BUTTON_ID_SIZE];
    char name[CLAW_BUTTON_NAME_SIZE];
    button_event_t event;
    uint32_t seq;
    uint8_t repeat_count;
    uint32_t pressed_time_ms;
    uint16_t hold_count;
    uint16_t threshold_ms;
    uint16_t clicks;
    uint64_t timestamp_ms;
} claw_button_event_t;

typedef struct {
    size_t queued;
    size_t capacity;
    size_t peak;
    uint64_t dropped;
} claw_button_watcher_stats_t;

typedef struct btn_context_t btn_context_t;
typedef struct btn_group_t btn_group_t;
typedef struct btn_device_t btn_device_t;
typedef struct btn_watcher_t btn_watcher_t;

typedef struct {
    btn_device_t *dev;
    button_event_t event;
    uint16_t threshold_ms;
    uint16_t clicks;
} btn_cb_slot_t;

struct btn_device_t {
    button_handle_t handle;
    btn_group_t *group;
    char id[CLAW_BUTTON_ID_SIZE];
    char name[CLAW_BUTTON_NAME_SIZE];
    char group_name[CLAW_BUTTON_GROUP_SIZE];
    uint8_t active_level;
    bool has_active_level;
    uint16_t long_press_ms[CLAW_BUTTON_MAX_TIERS];
    size_t long_press_count;
    uint16_t short_press_ms;
    uint16_t multi_clicks[CLAW_BUTTON_MAX_CLICKS];
    size_t multi_click_count;
    uint32_t registered_mask;
    btn_cb_slot_t slots[CLAW_BUTTON_MAX_CB_SLOTS];
    size_t slot_count;
    void *backend_priv;
};

struct btn_group_t {
    claw_button_kind_t kind;
    bool borrowed;
    bool closed;
    int ref_count;
    claw_lua_hw_lease_t lease;
    claw_lua_guard_t guard;
    lua_State *main_state;
    btn_context_t *ctx;
    btn_device_t *devices;
    size_t count;
};

const char *btn_event_to_str(button_event_t ev);

button_event_t btn_event_from_str(const char *s);

const char *btn_kind_to_str(claw_button_kind_t kind);

btn_context_t *btn_context_ensure(lua_State *L);

btn_context_t *btn_context_get(lua_State *L);

size_t btn_context_open_key_count(btn_context_t *ctx);

size_t btn_context_collect_open(btn_context_t *ctx, btn_device_t **out_devs, size_t max_devs);

btn_device_t *btn_context_find_device(btn_context_t *ctx, const char *id);

esp_err_t btn_group_create(lua_State *L, btn_context_t *ctx, claw_button_kind_t kind,
                           bool borrowed, size_t count, btn_group_t **out_group);

void btn_group_attach(btn_group_t *group);

esp_err_t btn_group_close(btn_group_t *group);

void btn_group_unref(btn_group_t *group);

esp_err_t btn_device_read_pressed(btn_device_t *dev, bool *out_pressed);

esp_err_t btn_device_set_timing(btn_device_t *dev, uint16_t long_press_ms, bool has_long,
                                uint16_t short_press_ms, bool has_short);

esp_err_t btn_watcher_create(lua_State *L, btn_context_t *ctx,
                             btn_device_t *const *devs, size_t dev_count,
                             uint32_t event_mask, size_t capacity,
                             btn_watcher_t **out_watcher);

void btn_watcher_close(btn_watcher_t *watcher);

void btn_watcher_destroy(btn_watcher_t *watcher);

bool btn_watcher_pop(btn_watcher_t *watcher, claw_button_event_t *out_event);

void btn_watcher_stats(btn_watcher_t *watcher, claw_button_watcher_stats_t *out_stats);

claw_lua_wait_source_t btn_watcher_wait_source(btn_watcher_t *watcher);

bool btn_watcher_is_closed(btn_watcher_t *watcher);

#ifdef __cplusplus
}
#endif
