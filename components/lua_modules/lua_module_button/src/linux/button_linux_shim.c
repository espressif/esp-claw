/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "iot_button.h"

#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"

#define BTN_SHIM_TICK_MS         5U
#define BTN_SHIM_DEBOUNCE_TICKS  2U
#define BTN_SHIM_SHORT_MS        180U
#define BTN_SHIM_LONG_MS         1500U
#define BTN_SHIM_HOLD_SERIAL_MS  20U
#define BTN_SHIM_TOLERANCE_MS    (BTN_SHIM_TICK_MS * 4U)

#define BTN_SHIM_SHORT_TICKS     (BTN_SHIM_SHORT_MS / BTN_SHIM_TICK_MS)
#define BTN_SHIM_LONG_TICKS      (BTN_SHIM_LONG_MS / BTN_SHIM_TICK_MS)
#define BTN_SHIM_SERIAL_TICKS    (BTN_SHIM_HOLD_SERIAL_MS / BTN_SHIM_TICK_MS)

#define BTN_SHIM_MS_TO_TICKS(ms, def_ticks) \
    ((0U == (ms)) ? (def_ticks) : (((ms) / BTN_SHIM_TICK_MS) ? ((ms) / BTN_SHIM_TICK_MS) : 1U))

enum {
    SHIM_STATE_IDLE = 0,
    SHIM_STATE_PRESSED,
    SHIM_STATE_REPEAT_WAIT,
    SHIM_STATE_REPEAT_PRESSED,
    SHIM_STATE_LONG_HOLD,
};

typedef struct {
    button_cb_t cb;
    void *usr_data;
    button_event_args_t event_args;
} shim_cb_info_t;

struct button_dev_t {
    uint32_t ticks;
    uint32_t long_press_ticks;
    uint32_t short_press_ticks;
    uint32_t long_press_hold_cnt;
    uint8_t repeat;
    uint8_t state;
    uint8_t debounce_cnt;
    uint8_t button_level;
    button_event_t event;
    button_driver_t *driver;
    shim_cb_info_t *cb_info[BUTTON_EVENT_MAX];
    size_t size[BUTTON_EVENT_MAX];
    int count[2];
    struct button_dev_t *next;
};

static struct button_dev_t *s_head = NULL;
static esp_timer_handle_t s_timer = NULL;
static bool s_timer_running = false;

static void shim_call_simple(struct button_dev_t *btn, button_event_t ev)
{
    if (!btn->cb_info[ev]) {
        return;
    }
    for (size_t i = 0; i < btn->size[ev]; i++) {
        btn->cb_info[ev][i].cb(btn, btn->cb_info[ev][i].usr_data);
    }
}

static uint32_t shim_abs_diff(uint32_t a, uint32_t b)
{
    return (a >= b) ? (a - b) : (b - a);
}

static void shim_step_button(struct button_dev_t *btn)
{
    uint8_t level = btn->driver->get_key_level(btn->driver);

    if (btn->state > SHIM_STATE_IDLE) {
        btn->ticks++;
    }

    if (level != btn->button_level) {
        if (++btn->debounce_cnt >= BTN_SHIM_DEBOUNCE_TICKS) {
            btn->button_level = level;
            btn->debounce_cnt = 0;
        }
    } else {
        btn->debounce_cnt = 0;
    }

    switch (btn->state) {
    case SHIM_STATE_IDLE:
        if (btn->button_level == BUTTON_ACTIVE) {
            btn->event = BUTTON_PRESS_DOWN;
            shim_call_simple(btn, BUTTON_PRESS_DOWN);
            btn->ticks = 0;
            btn->repeat = 1;
            btn->state = SHIM_STATE_PRESSED;
        } else {
            btn->event = BUTTON_NONE_PRESS;
        }
        break;

    case SHIM_STATE_PRESSED:
        if (btn->button_level != BUTTON_ACTIVE) {
            btn->event = BUTTON_PRESS_UP;
            shim_call_simple(btn, BUTTON_PRESS_UP);
            btn->ticks = 0;
            btn->state = SHIM_STATE_REPEAT_WAIT;
        } else if (btn->ticks >= btn->long_press_ticks) {
            btn->event = BUTTON_LONG_PRESS_START;
            btn->state = SHIM_STATE_LONG_HOLD;
            uint32_t pressed_ms = iot_button_get_pressed_time(btn);
            if (btn->cb_info[BUTTON_LONG_PRESS_START] && btn->count[0] == 0) {
                shim_cb_info_t *cbs = btn->cb_info[BUTTON_LONG_PRESS_START];
                uint32_t base_ms = btn->long_press_ticks * BTN_SHIM_TICK_MS;
                if (shim_abs_diff(pressed_ms, base_ms) <= BTN_SHIM_TOLERANCE_MS &&
                        cbs[0].event_args.long_press.press_time == base_ms) {
                    while (btn->count[0] < (int)btn->size[BUTTON_LONG_PRESS_START] &&
                            cbs[btn->count[0]].event_args.long_press.press_time == base_ms) {
                        cbs[btn->count[0]].cb(btn, cbs[btn->count[0]].usr_data);
                        btn->count[0]++;
                    }
                }
            }
        }
        break;

    case SHIM_STATE_REPEAT_WAIT:
        if (btn->button_level == BUTTON_ACTIVE) {
            btn->event = BUTTON_PRESS_DOWN;
            shim_call_simple(btn, BUTTON_PRESS_DOWN);
            btn->event = BUTTON_PRESS_REPEAT;
            btn->repeat++;
            shim_call_simple(btn, BUTTON_PRESS_REPEAT);
            btn->ticks = 0;
            btn->state = SHIM_STATE_REPEAT_PRESSED;
        } else if (btn->ticks > btn->short_press_ticks) {
            if (btn->repeat == 1) {
                btn->event = BUTTON_SINGLE_CLICK;
                shim_call_simple(btn, BUTTON_SINGLE_CLICK);
            } else if (btn->repeat == 2) {
                btn->event = BUTTON_DOUBLE_CLICK;
                shim_call_simple(btn, BUTTON_DOUBLE_CLICK);
            }

            btn->event = BUTTON_MULTIPLE_CLICK;
            for (size_t i = 0; i < btn->size[BUTTON_MULTIPLE_CLICK]; i++) {
                if (btn->repeat == btn->cb_info[BUTTON_MULTIPLE_CLICK][i].event_args.multiple_clicks.clicks) {
                    btn->cb_info[BUTTON_MULTIPLE_CLICK][i].cb(btn, btn->cb_info[BUTTON_MULTIPLE_CLICK][i].usr_data);
                }
            }

            btn->event = BUTTON_PRESS_REPEAT_DONE;
            shim_call_simple(btn, BUTTON_PRESS_REPEAT_DONE);
            btn->repeat = 0;
            btn->state = SHIM_STATE_IDLE;
            btn->event = BUTTON_PRESS_END;
            shim_call_simple(btn, BUTTON_PRESS_END);
        }
        break;

    case SHIM_STATE_REPEAT_PRESSED:
        if (btn->button_level != BUTTON_ACTIVE) {
            btn->event = BUTTON_PRESS_UP;
            shim_call_simple(btn, BUTTON_PRESS_UP);
            if (btn->ticks < btn->short_press_ticks) {
                btn->ticks = 0;
                btn->state = SHIM_STATE_REPEAT_WAIT;
            } else {
                btn->repeat = 0;
                btn->state = SHIM_STATE_IDLE;
                btn->event = BUTTON_PRESS_END;
                shim_call_simple(btn, BUTTON_PRESS_END);
            }
        }
        break;

    case SHIM_STATE_LONG_HOLD:
        if (btn->button_level == BUTTON_ACTIVE) {
            if (btn->ticks >= (btn->long_press_hold_cnt + 1U) * BTN_SHIM_SERIAL_TICKS + btn->long_press_ticks) {
                btn->event = BUTTON_LONG_PRESS_HOLD;
                btn->long_press_hold_cnt++;
                shim_call_simple(btn, BUTTON_LONG_PRESS_HOLD);
            }

            uint32_t pressed_ms = iot_button_get_pressed_time(btn);
            if (btn->cb_info[BUTTON_LONG_PRESS_START]) {
                shim_cb_info_t *cbs = btn->cb_info[BUTTON_LONG_PRESS_START];
                if (btn->count[0] < (int)btn->size[BUTTON_LONG_PRESS_START]) {
                    uint16_t target_ms = cbs[btn->count[0]].event_args.long_press.press_time;
                    if (btn->long_press_ticks * BTN_SHIM_TICK_MS > target_ms) {
                        for (int i = btn->count[0] + 1; i < (int)btn->size[BUTTON_LONG_PRESS_START]; i++) {
                            target_ms = cbs[i].event_args.long_press.press_time;
                            if (btn->long_press_ticks * BTN_SHIM_TICK_MS <= target_ms) {
                                btn->count[0] = i;
                                break;
                            }
                        }
                    }
                    if (btn->count[0] < (int)btn->size[BUTTON_LONG_PRESS_START] &&
                            shim_abs_diff(pressed_ms, target_ms) <= BTN_SHIM_TOLERANCE_MS) {
                        btn->event = BUTTON_LONG_PRESS_START;
                        while (btn->count[0] < (int)btn->size[BUTTON_LONG_PRESS_START] &&
                                cbs[btn->count[0]].event_args.long_press.press_time == target_ms) {
                            cbs[btn->count[0]].cb(btn, cbs[btn->count[0]].usr_data);
                            btn->count[0]++;
                        }
                    }
                }
            }

            if (btn->cb_info[BUTTON_LONG_PRESS_UP]) {
                shim_cb_info_t *cbs = btn->cb_info[BUTTON_LONG_PRESS_UP];
                if (btn->count[1] + 1 < (int)btn->size[BUTTON_LONG_PRESS_UP]) {
                    uint16_t target_ms = cbs[btn->count[1] + 1].event_args.long_press.press_time;
                    if (btn->long_press_ticks * BTN_SHIM_TICK_MS > target_ms) {
                        for (int i = btn->count[1] + 1; i < (int)btn->size[BUTTON_LONG_PRESS_UP]; i++) {
                            target_ms = cbs[i].event_args.long_press.press_time;
                            if (btn->long_press_ticks * BTN_SHIM_TICK_MS <= target_ms) {
                                btn->count[1] = i - 1;
                                break;
                            }
                        }
                    }
                    if (btn->count[1] + 1 < (int)btn->size[BUTTON_LONG_PRESS_UP] &&
                            shim_abs_diff(pressed_ms, target_ms) <= BTN_SHIM_TOLERANCE_MS) {
                        while (btn->count[1] + 1 < (int)btn->size[BUTTON_LONG_PRESS_UP] &&
                                cbs[btn->count[1] + 1].event_args.long_press.press_time == target_ms) {
                            btn->count[1]++;
                        }
                    }
                }
            }
        } else {
            btn->event = BUTTON_LONG_PRESS_UP;
            if (btn->cb_info[BUTTON_LONG_PRESS_UP] && btn->count[1] >= 0) {
                shim_cb_info_t *cbs = btn->cb_info[BUTTON_LONG_PRESS_UP];
                uint16_t matched_ms = cbs[btn->count[1]].event_args.long_press.press_time;
                while (btn->count[1] >= 0 && cbs[btn->count[1]].event_args.long_press.press_time == matched_ms) {
                    cbs[btn->count[1]].cb(btn, cbs[btn->count[1]].usr_data);
                    btn->count[1]--;
                }
                btn->count[1] = -1;
            }
            if (btn->cb_info[BUTTON_LONG_PRESS_START]) {
                btn->count[0] = 0;
            }

            btn->event = BUTTON_PRESS_UP;
            shim_call_simple(btn, BUTTON_PRESS_UP);
            btn->state = SHIM_STATE_IDLE;
            btn->long_press_hold_cnt = 0;
            btn->event = BUTTON_PRESS_END;
            shim_call_simple(btn, BUTTON_PRESS_END);
        }
        break;

    default:
        btn->state = SHIM_STATE_IDLE;
        break;
    }
}

static void shim_timer_cb(void *arg)
{
    (void)arg;
    for (struct button_dev_t *cur = s_head; cur != NULL; cur = cur->next) {
        shim_step_button(cur);
    }
}

esp_err_t iot_button_create(const button_config_t *config, const button_driver_t *driver, button_handle_t *ret_button)
{
    if (!config || !driver || !driver->get_key_level || !ret_button) {
        return ESP_ERR_INVALID_ARG;
    }

    struct button_dev_t *btn = calloc(1, sizeof(*btn));
    if (!btn) {
        return ESP_ERR_NO_MEM;
    }

    btn->driver = (button_driver_t *)driver;
    btn->long_press_ticks = BTN_SHIM_MS_TO_TICKS(config->long_press_time, BTN_SHIM_LONG_TICKS);
    btn->short_press_ticks = BTN_SHIM_MS_TO_TICKS(config->short_press_time, BTN_SHIM_SHORT_TICKS);
    btn->event = BUTTON_NONE_PRESS;
    btn->button_level = BUTTON_INACTIVE;
    btn->count[0] = 0;
    btn->count[1] = -1;
    btn->next = s_head;
    s_head = btn;

    if (!s_timer) {
        const esp_timer_create_args_t tcfg = {
            .callback = shim_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "button_shim",
        };
        esp_err_t err = esp_timer_create(&tcfg, &s_timer);
        if (err != ESP_OK) {
            s_head = btn->next;
            free(btn);
            return err;
        }
    }

    if (!s_timer_running) {
        esp_err_t err = esp_timer_start_periodic(s_timer, BTN_SHIM_TICK_MS * 1000U);
        if (err != ESP_OK) {
            s_head = btn->next;
            free(btn);
            return err;
        }
        s_timer_running = true;
    }

    *ret_button = btn;
    return ESP_OK;
}

esp_err_t iot_button_delete(button_handle_t btn_handle)
{
    if (!btn_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    struct button_dev_t *btn = btn_handle;

    for (int i = 0; i < BUTTON_EVENT_MAX; i++) {
        free(btn->cb_info[i]);
        btn->cb_info[i] = NULL;
    }

    if (btn->driver && btn->driver->del) {
        esp_err_t err = btn->driver->del(btn->driver);
        if (err != ESP_OK) {
            return err;
        }
    }

    struct button_dev_t **curr = &s_head;
    while (*curr) {
        if (*curr == btn) {
            *curr = btn->next;
            free(btn);
            break;
        }
        curr = &(*curr)->next;
    }

    if (!s_head && s_timer) {
        if (s_timer_running) {
            esp_timer_stop(s_timer);
            s_timer_running = false;
        }
        esp_timer_delete(s_timer);
        s_timer = NULL;
    }
    return ESP_OK;
}

esp_err_t iot_button_register_cb(button_handle_t btn_handle, button_event_t event,
                                 button_event_args_t *event_args, button_cb_t cb, void *usr_data)
{
    if (!btn_handle || event >= BUTTON_EVENT_MAX || !cb) {
        return ESP_ERR_INVALID_ARG;
    }
    if (event == BUTTON_MULTIPLE_CLICK && (!event_args || event_args->multiple_clicks.clicks == 0)) {
        return ESP_ERR_INVALID_ARG;
    }

    struct button_dev_t *btn = btn_handle;
    if (event == BUTTON_LONG_PRESS_START || event == BUTTON_LONG_PRESS_UP) {
        uint16_t press_ms = event_args ? event_args->long_press.press_time
                            : (uint16_t)(btn->long_press_ticks * BTN_SHIM_TICK_MS);
        if (press_ms / BTN_SHIM_TICK_MS <= btn->short_press_ticks) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    shim_cb_info_t *p = realloc(btn->cb_info[event], sizeof(shim_cb_info_t) * (btn->size[event] + 1U));
    if (!p) {
        return ESP_ERR_NO_MEM;
    }
    btn->cb_info[event] = p;

    shim_cb_info_t entry = {
        .cb = cb,
        .usr_data = usr_data,
    };

    if (event == BUTTON_LONG_PRESS_START || event == BUTTON_LONG_PRESS_UP) {
        uint16_t press_ms = event_args ? event_args->long_press.press_time : (uint16_t)(btn->long_press_ticks * BTN_SHIM_TICK_MS);
        if (press_ms / BTN_SHIM_TICK_MS <= btn->short_press_ticks) {
            return ESP_ERR_INVALID_ARG;
        }
        entry.event_args.long_press.press_time = press_ms;
        size_t pos = btn->size[event];
        while (pos > 0 && btn->cb_info[event][pos - 1].event_args.long_press.press_time > press_ms) {
            btn->cb_info[event][pos] = btn->cb_info[event][pos - 1];
            pos--;
        }
        btn->cb_info[event][pos] = entry;
        btn->size[event]++;
        if (btn->size[event] == 1) {
            if (event == BUTTON_LONG_PRESS_START) {
                btn->count[0] = 0;
            } else {
                btn->count[1] = -1;
            }
        }
        uint32_t press_ticks = press_ms / BTN_SHIM_TICK_MS;
        if (btn->short_press_ticks < press_ticks && press_ticks < btn->long_press_ticks) {
            btn->long_press_ticks = press_ticks;
        }
        return ESP_OK;
    }

    if (event == BUTTON_MULTIPLE_CLICK) {
        uint16_t clicks = event_args->multiple_clicks.clicks;
        entry.event_args.multiple_clicks.clicks = clicks;
        size_t pos = btn->size[event];
        while (pos > 0 && btn->cb_info[event][pos - 1].event_args.multiple_clicks.clicks > clicks) {
            btn->cb_info[event][pos] = btn->cb_info[event][pos - 1];
            pos--;
        }
        btn->cb_info[event][pos] = entry;
        btn->size[event]++;
        return ESP_OK;
    }

    btn->cb_info[event][btn->size[event]++] = entry;
    return ESP_OK;
}

esp_err_t iot_button_unregister_cb(button_handle_t btn_handle, button_event_t event,
                                   button_event_args_t *event_args)
{
    (void)event_args;
    if (!btn_handle || event >= BUTTON_EVENT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    struct button_dev_t *btn = btn_handle;
    if (!btn->cb_info[event]) {
        return ESP_ERR_INVALID_STATE;
    }
    free(btn->cb_info[event]);
    btn->cb_info[event] = NULL;
    btn->size[event] = 0;
    if (event == BUTTON_LONG_PRESS_START) {
        btn->count[0] = 0;
    } else if (event == BUTTON_LONG_PRESS_UP) {
        btn->count[1] = -1;
    }
    return ESP_OK;
}

button_event_t iot_button_get_event(button_handle_t btn_handle)
{
    return btn_handle ? btn_handle->event : BUTTON_NONE_PRESS;
}

uint8_t iot_button_get_repeat(button_handle_t btn_handle)
{
    return btn_handle ? btn_handle->repeat : 0;
}

uint32_t iot_button_get_pressed_time(button_handle_t btn_handle)
{
    return btn_handle ? (btn_handle->ticks * BTN_SHIM_TICK_MS) : 0;
}

uint16_t iot_button_get_long_press_hold_cnt(button_handle_t btn_handle)
{
    return btn_handle ? (uint16_t)btn_handle->long_press_hold_cnt : 0;
}

esp_err_t iot_button_set_param(button_handle_t btn_handle, button_param_t param, void *value)
{
    if (!btn_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t ms = (uint32_t)(uintptr_t)value;
    if (param == BUTTON_LONG_PRESS_TIME_MS) {
        btn_handle->long_press_ticks = BTN_SHIM_MS_TO_TICKS(ms, BTN_SHIM_LONG_TICKS);
    } else if (param == BUTTON_SHORT_PRESS_TIME_MS) {
        btn_handle->short_press_ticks = BTN_SHIM_MS_TO_TICKS(ms, BTN_SHIM_SHORT_TICKS);
    }
    return ESP_OK;
}

uint8_t iot_button_get_key_level(button_handle_t btn_handle)
{
    if (!btn_handle || !btn_handle->driver || !btn_handle->driver->get_key_level) {
        return 0;
    }
    return btn_handle->driver->get_key_level(btn_handle->driver);
}
