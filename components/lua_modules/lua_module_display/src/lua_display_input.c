/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_input.h"

#include <stdlib.h>
#include "display_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define INPUT_QUEUE_CAPACITY 32
#define INPUT_TAP_MAX_US (400 * 1000)
#define INPUT_SWIPE_MAX_US (700 * 1000)
#define INPUT_TAP_SLOP_MIN_PX 10
#define INPUT_TAP_SLOP_DIVISOR 40 /* of the shorter screen side */
#define INPUT_SWIPE_MIN_PX 24
#define INPUT_SWIPE_DIVISOR 10    /* of the shorter screen side */
#define INPUT_SAMPLE_EVENTS (DISPLAY_SERVICE_TOUCH_MAX_POINTS * 2 + 1)

static const char *TAG = "lua_display";

struct lua_display_input_t {
    portMUX_TYPE lock;                                       /* Guards the queue */
    lua_display_event_t queue[INPUT_QUEUE_CAPACITY];
    size_t head, count;
    display_service_touch_observer_handle_t observer;
    /* Touch tracking below runs only in the display service UI task. */
    display_service_touch_point_t points[DISPLAY_SERVICE_TOUCH_MAX_POINTS];
    uint8_t point_count;
    bool tracking, multi;
    int start_id, start_x, start_y, last_x, last_y;
    int64_t start_us;
    int tap_slop, swipe_min;
};

static void input_push_locked(lua_display_input_handle_t input, const lua_display_event_t *event)
{
    if (event->type == LUA_DISPLAY_EVENT_MOVE && input->count > 0) {
        lua_display_event_t *last = &input->queue[(input->head + input->count - 1) % INPUT_QUEUE_CAPACITY];
        if (last->type == LUA_DISPLAY_EVENT_MOVE && last->id == event->id) {
            *last = *event;
            return;
        }
    }
    if (input->count == INPUT_QUEUE_CAPACITY) {
        input->head = (input->head + 1) % INPUT_QUEUE_CAPACITY;
        --input->count;
    }
    input->queue[(input->head + input->count) % INPUT_QUEUE_CAPACITY] = *event;
    ++input->count;
}

static const display_service_touch_point_t *input_find(const display_service_touch_point_t *points, uint8_t count, int id)
{
    for (uint8_t i = 0; i < count; ++i) {
        if (points[i].id == id) {
            return &points[i];
        }
    }
    return NULL;
}

/* A single-point touch that ends quickly becomes a tap when it stayed in place or a swipe when it travelled. */
static bool input_gesture(lua_display_input_handle_t input, int64_t now, lua_display_event_t *event)
{
    int dx = input->last_x - input->start_x, dy = input->last_y - input->start_y;
    int64_t elapsed = now - input->start_us;
    int travel = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    *event = (lua_display_event_t) {
        .x = input->start_x, .y = input->start_y, .dx = dx, .dy = dy
    };
    if (travel <= input->tap_slop && elapsed <= INPUT_TAP_MAX_US) {
        event->type = LUA_DISPLAY_EVENT_TAP;
        return true;
    }
    if (travel >= input->swipe_min && elapsed <= INPUT_SWIPE_MAX_US) {
        event->type = LUA_DISPLAY_EVENT_SWIPE;
        return true;
    }
    return false;
}

static void input_observe(const display_service_touch_snapshot_t *snapshot, void *user_ctx)
{
    lua_display_input_handle_t input = user_ctx;
    lua_display_event_t events[INPUT_SAMPLE_EVENTS];
    size_t n = 0;
    int64_t now = esp_timer_get_time();
    uint8_t count = snapshot->count < DISPLAY_SERVICE_TOUCH_MAX_POINTS ? snapshot->count : DISPLAY_SERVICE_TOUCH_MAX_POINTS;
    bool idle = input->point_count == 0;
    for (uint8_t i = 0; i < input->point_count; ++i) {
        const display_service_touch_point_t *old = &input->points[i];
        if (input_find(snapshot->points, count, old->id) != NULL) {
            continue;
        }
        events[n++] = (lua_display_event_t) {
            .type = LUA_DISPLAY_EVENT_UP, .id = old->id, .x = (int)old->x, .y = (int)old->y
        };
        if (input->tracking && old->id == input->start_id) {
            input->tracking = false;
            if (!input->multi && input_gesture(input, now, &events[n])) {
                ++n;
            }
        }
    }
    for (uint8_t i = 0; i < count && n < INPUT_SAMPLE_EVENTS; ++i) {
        const display_service_touch_point_t *point = &snapshot->points[i];
        const display_service_touch_point_t *old = input_find(input->points, input->point_count, point->id);
        if (old != NULL && old->x == point->x && old->y == point->y) {
            continue;
        }
        events[n++] = (lua_display_event_t) {
            .type = old != NULL ? LUA_DISPLAY_EVENT_MOVE : LUA_DISPLAY_EVENT_DOWN,
            .id = point->id, .x = (int)point->x, .y = (int)point->y,
        };
        if (old == NULL && idle && !input->tracking) {
            input->tracking = true;
            input->multi = false;
            input->start_id = point->id;
            input->start_x = input->last_x = (int)point->x;
            input->start_y = input->last_y = (int)point->y;
            input->start_us = now;
        } else if (input->tracking && point->id == input->start_id) {
            input->last_x = (int)point->x;
            input->last_y = (int)point->y;
        }
    }
    if (count > 1) {
        input->multi = true;
    }
    for (uint8_t i = 0; i < count; ++i) {
        input->points[i] = snapshot->points[i];
    }
    input->point_count = count;
    if (n == 0) {
        return;
    }
    portENTER_CRITICAL(&input->lock);
    for (size_t i = 0; i < n; ++i) {
        input_push_locked(input, &events[i]);
    }
    portEXIT_CRITICAL(&input->lock);
}

esp_err_t lua_display_input_create(int width, int height, bool touch, lua_display_input_handle_t *ret_handle)
{
    if (ret_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    lua_display_input_handle_t input = calloc(1, sizeof(*input));
    if (input == NULL) {
        return ESP_ERR_NO_MEM;
    }
    portMUX_INITIALIZE(&input->lock);
    int side = width < height ? width : height;
    input->tap_slop = side / INPUT_TAP_SLOP_DIVISOR > INPUT_TAP_SLOP_MIN_PX ? side / INPUT_TAP_SLOP_DIVISOR : INPUT_TAP_SLOP_MIN_PX;
    input->swipe_min = side / INPUT_SWIPE_DIVISOR > INPUT_SWIPE_MIN_PX ? side / INPUT_SWIPE_DIVISOR : INPUT_SWIPE_MIN_PX;
    input->observer = DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID;
    if (touch) {
        esp_err_t err = display_service_add_touch_observer(input_observe, input, &input->observer);
        if (err != ESP_OK) {
            free(input);
            return err;
        }
    }
    *ret_handle = input;
    return ESP_OK;
}

void lua_display_input_delete(lua_display_input_handle_t handle)
{
    if (handle == NULL) {
        return;
    }
    if (handle->observer != DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID) {
        esp_err_t err = display_service_remove_touch_observer(handle->observer);
        if (err != ESP_OK) {
            /* The observer may still run, so leak the queue rather than free memory it writes. */
            ESP_LOGE(TAG, "touch observer removal failed: %s", esp_err_to_name(err));
            return;
        }
    }
    free(handle);
}

bool lua_display_input_pop(lua_display_input_handle_t handle, lua_display_event_t *event)
{
    portENTER_CRITICAL(&handle->lock);
    bool taken = handle->count > 0;
    if (taken) {
        *event = handle->queue[handle->head];
        handle->head = (handle->head + 1) % INPUT_QUEUE_CAPACITY;
        --handle->count;
    }
    portEXIT_CRITICAL(&handle->lock);
    return taken;
}
