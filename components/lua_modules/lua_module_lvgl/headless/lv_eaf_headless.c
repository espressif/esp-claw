/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lv_eaf.h"

#include <stdlib.h>
#include <string.h>

#define LV_EAF_HEADLESS_LOOP_FOREVER (-1)
#define LV_EAF_HEADLESS_DEFAULT_FRAME_DELAY_MS 100
#define LV_EAF_HEADLESS_DATA_SRC "<src_data>"

typedef struct {
    char *src;
    int32_t loop_count;
    bool loop_enabled;
    uint32_t frame_delay_ms;
    bool paused;
} lv_eaf_headless_t;

static lv_eaf_headless_t *lv_eaf_headless_state(lv_obj_t *obj)
{
    return obj ? (lv_eaf_headless_t *)lv_obj_get_user_data(obj) : NULL;
}

static void lv_eaf_headless_delete_cb(lv_event_t *event)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(event);
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);

    if (!state) {
        return;
    }
    free(state->src);
    free(state);
    lv_obj_set_user_data(obj, NULL);
}

lv_obj_t *lv_eaf_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_eaf_headless_t *state;

    if (!obj) {
        return NULL;
    }
    state = (lv_eaf_headless_t *)calloc(1, sizeof(*state));
    if (!state) {
        lv_obj_delete(obj);
        return NULL;
    }
    state->loop_count = LV_EAF_HEADLESS_LOOP_FOREVER;
    state->loop_enabled = true;
    state->frame_delay_ms = LV_EAF_HEADLESS_DEFAULT_FRAME_DELAY_MS;
    lv_obj_set_user_data(obj, state);
    lv_obj_add_event_cb(obj, lv_eaf_headless_delete_cb, LV_EVENT_DELETE, NULL);
    return obj;
}

void lv_eaf_set_src(lv_obj_t *obj, const void *src)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    char *copy = NULL;

    if (!state) {
        return;
    }
    if (src) {
        copy = strdup((const char *)src);
        if (!copy) {
            return;
        }
    }
    free(state->src);
    state->src = copy;
}

void lv_eaf_set_src_data(lv_obj_t *obj, const void *data, size_t len)
{
    (void)data;
    (void)len;
    lv_eaf_set_src(obj, LV_EAF_HEADLESS_DATA_SRC);
}

void lv_eaf_restart(lv_obj_t *obj)
{
    (void)obj;
}

void lv_eaf_pause(lv_obj_t *obj)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    if (state) {
        state->paused = true;
    }
}

void lv_eaf_resume(lv_obj_t *obj)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    if (state) {
        state->paused = false;
    }
}

bool lv_eaf_is_loaded(lv_obj_t *obj)
{
    (void)obj;
    return false;
}

int32_t lv_eaf_get_total_frames(lv_obj_t *obj)
{
    (void)obj;
    return 0;
}

int32_t lv_eaf_get_current_frame(lv_obj_t *obj)
{
    (void)obj;
    return 0;
}

void lv_eaf_set_loop_count(lv_obj_t *obj, int32_t count)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    if (state) {
        state->loop_count = count;
    }
}

int32_t lv_eaf_get_loop_count(lv_obj_t *obj)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    return state ? state->loop_count : LV_EAF_HEADLESS_LOOP_FOREVER;
}

void lv_eaf_set_loop_enabled(lv_obj_t *obj, bool enable)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    if (state) {
        state->loop_enabled = enable;
    }
}

bool lv_eaf_get_loop_enabled(lv_obj_t *obj)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    return state ? state->loop_enabled : false;
}

void lv_eaf_set_frame_delay(lv_obj_t *obj, uint32_t delay)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    if (state) {
        state->frame_delay_ms = delay;
    }
}

uint32_t lv_eaf_get_frame_delay(lv_obj_t *obj)
{
    lv_eaf_headless_t *state = lv_eaf_headless_state(obj);
    return state ? state->frame_delay_ms : 0;
}
