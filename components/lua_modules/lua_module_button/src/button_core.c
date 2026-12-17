/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "button_core.h"

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"

static const char *TAG = "lua_button";
static const char s_ctx_registry_key = 0;

typedef struct btn_group_node {
    btn_group_t *group;
    struct btn_group_node *next;
} btn_group_node_t;

struct btn_watcher_t {
    btn_context_t *ctx;
    claw_button_event_t *ring;
    size_t capacity;
    size_t head;
    size_t count;
    size_t peak;
    uint64_t dropped;
    uint32_t event_mask;
    btn_device_t **filter_devs;
    size_t filter_count;
#ifdef ESP_PLATFORM
    portMUX_TYPE lock;
#else
    SemaphoreHandle_t lock;
#endif
    claw_lua_waker_handle_t waker;
    claw_lua_guard_t guard;
    bool waiting;
    bool closed;
    struct btn_watcher_t *next;
};

struct btn_context_t {
#ifdef ESP_PLATFORM
    portMUX_TYPE lock;
#else
    SemaphoreHandle_t lock;
#endif
    btn_group_node_t *groups;
    btn_watcher_t *watchers;
    size_t open_key_count;
    size_t watcher_count;
    uint32_t next_seq;
};

static inline void lock_init(
#ifdef ESP_PLATFORM
    portMUX_TYPE *lock
#else
    SemaphoreHandle_t *lock
#endif
)
{
#ifdef ESP_PLATFORM
    *lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
#else
    *lock = xSemaphoreCreateMutex();
#endif
}

static inline void lock_deinit(
#ifdef ESP_PLATFORM
    portMUX_TYPE *lock
#else
    SemaphoreHandle_t *lock
#endif
)
{
#ifdef ESP_PLATFORM
    (void)lock;
#else
    if (*lock) {
        vSemaphoreDelete(*lock);
        *lock = NULL;
    }
#endif
}

static inline void lock_acquire(
#ifdef ESP_PLATFORM
    portMUX_TYPE *lock
#else
    SemaphoreHandle_t *lock
#endif
)
{
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(lock);
#else
    xSemaphoreTake(*lock, portMAX_DELAY);
#endif
}

static inline void lock_release(
#ifdef ESP_PLATFORM
    portMUX_TYPE *lock
#else
    SemaphoreHandle_t *lock
#endif
)
{
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(lock);
#else
    xSemaphoreGive(*lock);
#endif
}

static const char *const s_event_names[BUTTON_EVENT_MAX] = {
    "press_down",
    "press_up",
    "press_repeat",
    "press_repeat_done",
    "single_click",
    "double_click",
    "multiple_click",
    "long_press_start",
    "long_press_hold",
    "long_press_up",
    "press_end",
};

const char *btn_event_to_str(button_event_t ev)
{
    if ((unsigned)ev < BUTTON_EVENT_MAX) {
        return s_event_names[ev];
    }
    return "unknown";
}

button_event_t btn_event_from_str(const char *s)
{
    if (!s) {
        return BUTTON_EVENT_MAX;
    }
    for (int i = 0; i < BUTTON_EVENT_MAX; i++) {
        if (strcmp(s, s_event_names[i]) == 0) {
            return (button_event_t)i;
        }
    }
    return BUTTON_EVENT_MAX;
}

const char *btn_kind_to_str(claw_button_kind_t kind)
{
    switch (kind) {
    case CLAW_BUTTON_KIND_BOARD:
        return "board";
    case CLAW_BUTTON_KIND_GPIO:
        return "gpio";
    case CLAW_BUTTON_KIND_ADC:
        return "adc";
    case CLAW_BUTTON_KIND_MATRIX:
        return "matrix";
    case CLAW_BUTTON_KIND_MOCK:
        return "mock";
    default:
        return "unknown";
    }
}

static bool event_is_droppable(button_event_t ev)
{
    return ev == BUTTON_LONG_PRESS_HOLD || ev == BUTTON_PRESS_REPEAT;
}

static bool watcher_matches_device(const btn_watcher_t *w, const btn_device_t *dev)
{
    if (w->filter_count == 0) {
        return true;
    }
    for (size_t i = 0; i < w->filter_count; i++) {
        if (w->filter_devs[i] == dev) {
            return true;
        }
    }
    return false;
}

/* Enqueue one event into a watcher ring buffer under w->lock with priority backpressure. */
static claw_lua_waker_handle_t watcher_push_locked(btn_watcher_t *w, const claw_button_event_t *ev)
{
    claw_lua_waker_handle_t wake = NULL;
    lock_acquire(&w->lock);
    if (w->closed) {
        lock_release(&w->lock);
        return NULL;
    }

    if (w->count == w->capacity) {
        /* Coalesce consecutive hold events at the tail for the same button. */
        if (ev->event == BUTTON_LONG_PRESS_HOLD && w->count > 0) {
            size_t tail_idx = (w->head + w->count - 1U) % w->capacity;
            if (w->ring[tail_idx].event == BUTTON_LONG_PRESS_HOLD &&
                    strcmp(w->ring[tail_idx].id, ev->id) == 0) {
                w->ring[tail_idx] = *ev;
                w->dropped++;
                if (w->waiting && w->waker) {
                    wake = w->waker;
                    claw_lua_waker_retain(wake);
                }
                lock_release(&w->lock);
                return wake;
            }
        }

        /* Prefer evicting the oldest droppable event before dropping critical transitions. */
        size_t evict_offset = 0;
        if (!event_is_droppable(ev->event)) {
            bool found_droppable = false;
            for (size_t i = 0; i < w->count; i++) {
                size_t slot = (w->head + i) % w->capacity;
                if (event_is_droppable(w->ring[slot].event)) {
                    evict_offset = i;
                    found_droppable = true;
                    break;
                }
            }
            if (found_droppable) {
                for (size_t i = evict_offset; i + 1U < w->count; i++) {
                    size_t dst = (w->head + i) % w->capacity;
                    size_t src = (w->head + i + 1U) % w->capacity;
                    w->ring[dst] = w->ring[src];
                }
                w->count--;
                w->dropped++;
            } else {
                w->head = (w->head + 1U) % w->capacity;
                w->count--;
                w->dropped++;
            }
        } else {
            w->head = (w->head + 1U) % w->capacity;
            w->count--;
            w->dropped++;
        }
    }

    size_t tail = (w->head + w->count) % w->capacity;
    w->ring[tail] = *ev;
    w->count++;
    if (w->count > w->peak) {
        w->peak = w->count;
    }
    if (w->waiting && w->waker) {
        wake = w->waker;
        claw_lua_waker_retain(wake);
    }
    lock_release(&w->lock);
    return wake;
}

static void btn_timer_event_cb(void *btn_handle, void *user_data)
{
    (void)btn_handle;
    btn_cb_slot_t *slot = user_data;
    if (!slot || !slot->dev || !slot->dev->group || !slot->dev->group->ctx) {
        return;
    }

    btn_device_t *dev = slot->dev;
    btn_group_t *group = dev->group;
    btn_context_t *ctx = group->ctx;
    if (group->closed) {
        return;
    }

    claw_button_event_t ev = {
        .event = slot->event,
        .repeat_count = iot_button_get_repeat(dev->handle),
        .pressed_time_ms = iot_button_get_pressed_time(dev->handle),
        .hold_count = (slot->event == BUTTON_LONG_PRESS_HOLD) ? iot_button_get_long_press_hold_cnt(dev->handle) : 0,
        .threshold_ms = slot->threshold_ms,
        .clicks = slot->clicks,
        .timestamp_ms = (uint64_t)(esp_timer_get_time() / 1000LL),
    };
    memcpy(ev.id, dev->id, sizeof(ev.id));
    memcpy(ev.name, dev->name, sizeof(ev.name));

    claw_lua_waker_handle_t wakes[CONFIG_LUA_MODULE_BUTTON_MAX_WATCHERS_PER_VM];
    size_t wake_count = 0;

    lock_acquire(&ctx->lock);
    ev.seq = ++ctx->next_seq;
    for (btn_watcher_t *w = ctx->watchers; w != NULL; w = w->next) {
        if ((w->event_mask & (1U << (unsigned)ev.event)) == 0U) {
            continue;
        }
        if (!watcher_matches_device(w, dev)) {
            continue;
        }
        claw_lua_waker_handle_t wake = watcher_push_locked(w, &ev);
        if (wake && wake_count < CONFIG_LUA_MODULE_BUTTON_MAX_WATCHERS_PER_VM) {
            wakes[wake_count++] = wake;
        } else if (wake) {
            claw_lua_waker_release(wake);
        }
    }
    lock_release(&ctx->lock);

    for (size_t i = 0; i < wake_count; i++) {
        claw_lua_waker_wake(wakes[i]);
        claw_lua_waker_release(wakes[i]);
    }
}

typedef struct {
    btn_device_t *dev;
    uint32_t target_mask;
} btn_sync_cb_args_t;

static esp_err_t btn_sync_callbacks_on_timer(void *arg)
{
    btn_sync_cb_args_t *req = arg;
    btn_device_t *dev = req->dev;
    if (!dev->handle) {
        return ESP_OK;
    }

    /* Unregister everything first (always pass NULL event_args to avoid upstream realloc bug). */
    for (int i = 0; i < BUTTON_EVENT_MAX; i++) {
        if (dev->registered_mask & (1U << (unsigned)i)) {
            esp_err_t err = iot_button_unregister_cb(dev->handle, (button_event_t)i, NULL);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "unregister_cb failed on %s event %d: %s", dev->id, i, esp_err_to_name(err));
            }
        }
    }
    dev->registered_mask = 0;
    dev->slot_count = 0;

    if (req->target_mask == 0) {
        return ESP_OK;
    }

    for (int i = 0; i < BUTTON_EVENT_MAX; i++) {
        button_event_t ev = (button_event_t)i;
        if ((req->target_mask & (1U << (unsigned)i)) == 0U) {
            continue;
        }

        if (ev == BUTTON_MULTIPLE_CLICK) {
            if (dev->multi_click_count == 0) {
                continue;
            }
            for (size_t k = 0; k < dev->multi_click_count; k++) {
                if (dev->slot_count >= CLAW_BUTTON_MAX_CB_SLOTS) {
                    return ESP_ERR_NO_MEM;
                }
                btn_cb_slot_t *slot = &dev->slots[dev->slot_count];
                *slot = (btn_cb_slot_t) {
                    .dev = dev,
                    .event = ev,
                    .clicks = dev->multi_clicks[k],
                };
                button_event_args_t args = {
                    .multiple_clicks.clicks = dev->multi_clicks[k],
                };
                esp_err_t err = iot_button_register_cb(dev->handle, ev, &args, btn_timer_event_cb, slot);
                if (err != ESP_OK) {
                    return err;
                }
                dev->slot_count++;
                dev->registered_mask |= (1U << (unsigned)i);
            }
        } else if (ev == BUTTON_LONG_PRESS_START || ev == BUTTON_LONG_PRESS_UP) {
            if (dev->long_press_count > 0) {
                for (size_t k = 0; k < dev->long_press_count; k++) {
                    if (dev->slot_count >= CLAW_BUTTON_MAX_CB_SLOTS) {
                        return ESP_ERR_NO_MEM;
                    }
                    btn_cb_slot_t *slot = &dev->slots[dev->slot_count];
                    *slot = (btn_cb_slot_t) {
                        .dev = dev,
                        .event = ev,
                        .threshold_ms = dev->long_press_ms[k],
                    };
                    button_event_args_t args = {
                        .long_press.press_time = dev->long_press_ms[k],
                    };
                    esp_err_t err = iot_button_register_cb(dev->handle, ev, &args, btn_timer_event_cb, slot);
                    if (err != ESP_OK) {
                        return err;
                    }
                    dev->slot_count++;
                    dev->registered_mask |= (1U << (unsigned)i);
                }
            } else {
                if (dev->slot_count >= CLAW_BUTTON_MAX_CB_SLOTS) {
                    return ESP_ERR_NO_MEM;
                }
                btn_cb_slot_t *slot = &dev->slots[dev->slot_count];
                *slot = (btn_cb_slot_t) {
                    .dev = dev,
                    .event = ev,
                    .threshold_ms = CLAW_BUTTON_DEFAULT_LONG_MS,
                };
                esp_err_t err = iot_button_register_cb(dev->handle, ev, NULL, btn_timer_event_cb, slot);
                if (err != ESP_OK) {
                    return err;
                }
                dev->slot_count++;
                dev->registered_mask |= (1U << (unsigned)i);
            }
        } else {
            if (dev->slot_count >= CLAW_BUTTON_MAX_CB_SLOTS) {
                return ESP_ERR_NO_MEM;
            }
            btn_cb_slot_t *slot = &dev->slots[dev->slot_count];
            *slot = (btn_cb_slot_t) {
                .dev = dev,
                .event = ev,
            };
            esp_err_t err = iot_button_register_cb(dev->handle, ev, NULL, btn_timer_event_cb, slot);
            if (err != ESP_OK) {
                return err;
            }
            dev->slot_count++;
            dev->registered_mask |= (1U << (unsigned)i);
        }
    }

    return ESP_OK;
}

/* Recompute which events are currently needed by active watchers for one device. */
static uint32_t compute_device_desired_mask(btn_context_t *ctx, btn_device_t *dev)
{
    uint32_t mask = 0;
    lock_acquire(&ctx->lock);
    for (btn_watcher_t *w = ctx->watchers; w != NULL; w = w->next) {
        if (!w->closed && watcher_matches_device(w, dev)) {
            mask |= w->event_mask;
        }
    }
    lock_release(&ctx->lock);
    return mask;
}

static esp_err_t sync_device_subscriptions(btn_device_t *dev)
{
    if (!dev || !dev->group || dev->group->closed || !dev->handle) {
        return ESP_OK;
    }
    uint32_t mask = compute_device_desired_mask(dev->group->ctx, dev);
    if (mask == dev->registered_mask) {
        return ESP_OK;
    }
    btn_sync_cb_args_t req = {
        .dev = dev,
        .target_mask = mask,
    };
    return claw_lua_hw_timer_call(btn_sync_callbacks_on_timer, &req);
}

static void sync_all_subscriptions(btn_context_t *ctx)
{
    for (btn_group_node_t *gn = ctx->groups; gn != NULL; gn = gn->next) {
        if (gn->group->closed) {
            continue;
        }
        for (size_t i = 0; i < gn->group->count; i++) {
            esp_err_t err = sync_device_subscriptions(&gn->group->devices[i]);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "sync subscriptions failed on %s: %s",
                         gn->group->devices[i].id, esp_err_to_name(err));
            }
        }
    }
}

static int btn_context_gc(lua_State *L)
{
    btn_context_t *ctx = lua_touserdata(L, 1);
    if (!ctx) {
        return 0;
    }
    /* Guards have already torn down groups and watchers before __gc runs. */
    lock_deinit(&ctx->lock);
    return 0;
}

btn_context_t *btn_context_get(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_ctx_registry_key);
    btn_context_t *ctx = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return ctx;
}

btn_context_t *btn_context_ensure(lua_State *L)
{
    btn_context_t *ctx = btn_context_get(L);
    if (ctx) {
        return ctx;
    }
    ctx = lua_newuserdata(L, sizeof(*ctx));
    memset(ctx, 0, sizeof(*ctx));
    lock_init(&ctx->lock);
#ifndef ESP_PLATFORM
    if (!ctx->lock) {
        lua_pop(L, 1);
        luaL_error(L, "button: out of memory creating context lock");
        return NULL;
    }
#endif
    if (luaL_newmetatable(L, "button.context")) {
        lua_pushcfunction(L, btn_context_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &s_ctx_registry_key);
    return ctx;
}

size_t btn_context_open_key_count(btn_context_t *ctx)
{
    return ctx ? ctx->open_key_count : 0;
}

size_t btn_context_collect_open(btn_context_t *ctx, btn_device_t **out_devs, size_t max_devs)
{
    if (!ctx || !out_devs || max_devs == 0) {
        return 0;
    }
    size_t n = 0;
    for (btn_group_node_t *gn = ctx->groups; gn != NULL && n < max_devs; gn = gn->next) {
        if (gn->group->closed) {
            continue;
        }
        for (size_t i = 0; i < gn->group->count && n < max_devs; i++) {
            out_devs[n++] = &gn->group->devices[i];
        }
    }
    return n;
}

btn_device_t *btn_context_find_device(btn_context_t *ctx, const char *id)
{
    if (!ctx || !id) {
        return NULL;
    }
    for (btn_group_node_t *gn = ctx->groups; gn != NULL; gn = gn->next) {
        if (gn->group->closed) {
            continue;
        }
        for (size_t i = 0; i < gn->group->count; i++) {
            if (strcmp(gn->group->devices[i].id, id) == 0) {
                return &gn->group->devices[i];
            }
        }
    }
    return NULL;
}

typedef struct {
    btn_group_t *group;
} btn_group_teardown_args_t;

static esp_err_t btn_group_teardown_on_timer(void *arg)
{
    btn_group_teardown_args_t *req = arg;
    btn_group_t *group = req->group;
    esp_err_t first_err = ESP_OK;

    for (size_t i = 0; i < group->count; i++) {
        btn_device_t *dev = &group->devices[i];
        if (!dev->handle) {
            continue;
        }
        for (int ev = 0; ev < BUTTON_EVENT_MAX; ev++) {
            if (dev->registered_mask & (1U << (unsigned)ev)) {
                (void)iot_button_unregister_cb(dev->handle, (button_event_t)ev, NULL);
            }
        }
        dev->registered_mask = 0;
        dev->slot_count = 0;

        if (!group->borrowed) {
            esp_err_t err = iot_button_delete(dev->handle);
            if (err != ESP_OK && first_err == ESP_OK) {
                first_err = err;
            }
        }
        dev->handle = NULL;
    }

    return first_err;
}

static void btn_group_guard_release(claw_lua_guard_t *guard)
{
    btn_group_t *group = (btn_group_t *)((char *)guard - offsetof(btn_group_t, guard));
    (void)btn_group_close(group);
}

esp_err_t btn_group_create(lua_State *L, btn_context_t *ctx, claw_button_kind_t kind,
                           bool borrowed, size_t count, btn_group_t **out_group)
{
    if (!ctx || count == 0 || !out_group) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ctx->open_key_count + count > CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM) {
        return ESP_ERR_NO_MEM;
    }

    btn_group_t *group = calloc(1, sizeof(*group));
    if (!group) {
        return ESP_ERR_NO_MEM;
    }
    group->devices = calloc(count, sizeof(btn_device_t));
    if (!group->devices) {
        free(group);
        return ESP_ERR_NO_MEM;
    }

    group->kind = kind;
    group->borrowed = borrowed;
    group->count = count;
    group->ctx = ctx;

    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    group->main_state = lua_tothread(L, -1);
    lua_pop(L, 1);

    for (size_t i = 0; i < count; i++) {
        group->devices[i].group = group;
        group->devices[i].short_press_ms = CLAW_BUTTON_DEFAULT_SHORT_MS;
    }

    *out_group = group;
    return ESP_OK;
}

void btn_group_attach(btn_group_t *group)
{
    btn_context_t *ctx = group->ctx;
    btn_group_node_t *node = calloc(1, sizeof(*node));
    if (node) {
        node->group = group;
        node->next = ctx->groups;
        ctx->groups = node;
    }
    ctx->open_key_count += group->count;
    claw_lua_guard_attach(group->main_state, &group->guard, "button.group", btn_group_guard_release);
}

static void unlink_group_node(btn_context_t *ctx, btn_group_t *group)
{
    btn_group_node_t **cur = &ctx->groups;
    while (*cur) {
        if ((*cur)->group == group) {
            btn_group_node_t *victim = *cur;
            *cur = victim->next;
            free(victim);
            if (ctx->open_key_count >= group->count) {
                ctx->open_key_count -= group->count;
            }
            break;
        }
        cur = &(*cur)->next;
    }
}

esp_err_t btn_group_close(btn_group_t *group)
{
    if (!group || group->closed) {
        return ESP_OK;
    }

    group->closed = true;
    claw_lua_guard_detach(&group->guard);

    bool has_handles = false;
    for (size_t i = 0; i < group->count; i++) {
        if (group->devices[i].handle) {
            has_handles = true;
            break;
        }
    }

    esp_err_t err = ESP_OK;
    if (has_handles) {
        btn_group_teardown_args_t req = { .group = group };
        err = claw_lua_hw_timer_call(btn_group_teardown_on_timer, &req);
    }

    for (size_t i = 0; i < group->count; i++) {
        free(group->devices[i].backend_priv);
        group->devices[i].backend_priv = NULL;
    }

    unlink_group_node(group->ctx, group);

    esp_err_t rel_err = claw_lua_hw_release(&group->lease);
    if (err == ESP_OK) {
        err = rel_err;
    }
    return err;
}

void btn_group_unref(btn_group_t *group)
{
    if (!group) {
        return;
    }
    if (group->ref_count > 0) {
        group->ref_count--;
    }
    if (group->ref_count == 0) {
        if (!group->closed) {
            (void)btn_group_close(group);
        }
        free(group->devices);
        group->devices = NULL;
        free(group);
    }
}

typedef struct {
    btn_device_t *dev;
    bool pressed;
    uint16_t long_ms;
    bool has_long;
    uint16_t short_ms;
    bool has_short;
} btn_dev_op_args_t;

static esp_err_t btn_read_pressed_on_timer(void *arg)
{
    btn_dev_op_args_t *op = arg;
    if (!op->dev->handle) {
        return ESP_ERR_INVALID_STATE;
    }
    op->pressed = iot_button_get_key_level(op->dev->handle) != 0;
    return ESP_OK;
}

esp_err_t btn_device_read_pressed(btn_device_t *dev, bool *out_pressed)
{
    if (!dev || !dev->group || dev->group->closed || !out_pressed) {
        return ESP_ERR_INVALID_STATE;
    }
    btn_dev_op_args_t op = { .dev = dev };
    esp_err_t err = claw_lua_hw_timer_call(btn_read_pressed_on_timer, &op);
    if (err == ESP_OK) {
        *out_pressed = op.pressed;
    }
    return err;
}

static esp_err_t btn_set_timing_on_timer(void *arg)
{
    btn_dev_op_args_t *op = arg;
    btn_device_t *dev = op->dev;
    if (!dev->handle) {
        return ESP_ERR_INVALID_STATE;
    }
    if (op->has_short) {
        esp_err_t err = iot_button_set_param(dev->handle, BUTTON_SHORT_PRESS_TIME_MS,
                                             (void *)(uintptr_t)op->short_ms);
        if (err != ESP_OK) {
            return err;
        }
        dev->short_press_ms = op->short_ms;
    }
    if (op->has_long) {
        esp_err_t err = iot_button_set_param(dev->handle, BUTTON_LONG_PRESS_TIME_MS,
                                             (void *)(uintptr_t)op->long_ms);
        if (err != ESP_OK) {
            return err;
        }
        dev->long_press_ms[0] = op->long_ms;
        dev->long_press_count = 1;
        uint32_t long_bits = (1U << (unsigned)BUTTON_LONG_PRESS_START) |
                             (1U << (unsigned)BUTTON_LONG_PRESS_UP);
        if ((dev->registered_mask & long_bits) != 0U) {
            btn_sync_cb_args_t sync_req = {
                .dev = dev,
                .target_mask = dev->registered_mask,
            };
            return btn_sync_callbacks_on_timer(&sync_req);
        }
    }
    return ESP_OK;
}

esp_err_t btn_device_set_timing(btn_device_t *dev, uint16_t long_press_ms, bool has_long,
                                uint16_t short_press_ms, bool has_short)
{
    if (!dev || !dev->group || dev->group->closed) {
        return ESP_ERR_INVALID_STATE;
    }
    btn_dev_op_args_t op = {
        .dev = dev,
        .long_ms = long_press_ms,
        .has_long = has_long,
        .short_ms = short_press_ms,
        .has_short = has_short,
    };
    return claw_lua_hw_timer_call(btn_set_timing_on_timer, &op);
}

static bool watcher_wait_ready(void *vctx)
{
    btn_watcher_t *w = vctx;
    lock_acquire(&w->lock);
    bool ready = w->count > 0 || w->closed;
    lock_release(&w->lock);
    return ready;
}

static void watcher_wait_bind(void *vctx, claw_lua_wait_node_t *node)
{
    btn_watcher_t *w = vctx;
    claw_lua_waker_handle_t incoming = node ? node->waker : NULL;
    claw_lua_waker_handle_t old = NULL;

    if (incoming) {
        claw_lua_waker_retain(incoming);
    }
    lock_acquire(&w->lock);
    if (incoming && w->waker != incoming) {
        old = w->waker;
        w->waker = incoming;
        incoming = NULL;
    }
    w->waiting = true;
    lock_release(&w->lock);

    claw_lua_waker_release(incoming);
    claw_lua_waker_release(old);
}

static void watcher_wait_unbind(void *vctx, claw_lua_wait_node_t *node)
{
    (void)node;
    btn_watcher_t *w = vctx;
    lock_acquire(&w->lock);
    w->waiting = false;
    lock_release(&w->lock);
}

static const claw_lua_wait_ops_t s_watcher_wait_ops = {
    .ready = watcher_wait_ready,
    .bind = watcher_wait_bind,
    .unbind = watcher_wait_unbind,
};

static void btn_watcher_guard_release(claw_lua_guard_t *guard)
{
    btn_watcher_t *w = (btn_watcher_t *)((char *)guard - offsetof(btn_watcher_t, guard));
    btn_watcher_close(w);
}

esp_err_t btn_watcher_create(lua_State *L, btn_context_t *ctx,
                             btn_device_t *const *devs, size_t dev_count,
                             uint32_t event_mask, size_t capacity,
                             btn_watcher_t **out_watcher)
{
    if (!ctx || !out_watcher || capacity < CLAW_BUTTON_MIN_QUEUE_SIZE ||
            capacity > CLAW_BUTTON_MAX_QUEUE_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ctx->watcher_count >= CONFIG_LUA_MODULE_BUTTON_MAX_WATCHERS_PER_VM) {
        return ESP_ERR_NO_MEM;
    }

    btn_watcher_t *w = calloc(1, sizeof(*w));
    if (!w) {
        return ESP_ERR_NO_MEM;
    }
    w->ring = calloc(capacity, sizeof(claw_button_event_t));
    if (!w->ring) {
        free(w);
        return ESP_ERR_NO_MEM;
    }
    if (dev_count > 0) {
        w->filter_devs = calloc(dev_count, sizeof(btn_device_t *));
        if (!w->filter_devs) {
            free(w->ring);
            free(w);
            return ESP_ERR_NO_MEM;
        }
        memcpy(w->filter_devs, devs, dev_count * sizeof(btn_device_t *));
        w->filter_count = dev_count;
    }

    lock_init(&w->lock);
#ifndef ESP_PLATFORM
    if (!w->lock) {
        free(w->filter_devs);
        free(w->ring);
        free(w);
        return ESP_ERR_NO_MEM;
    }
#endif

    w->ctx = ctx;
    w->capacity = capacity;
    w->event_mask = event_mask;

    lock_acquire(&ctx->lock);
    w->next = ctx->watchers;
    ctx->watchers = w;
    ctx->watcher_count++;
    lock_release(&ctx->lock);

    claw_lua_guard_attach(L, &w->guard, "button.watcher", btn_watcher_guard_release);
    sync_all_subscriptions(ctx);

    *out_watcher = w;
    return ESP_OK;
}

void btn_watcher_close(btn_watcher_t *w)
{
    if (!w) {
        return;
    }
    claw_lua_guard_detach(&w->guard);

    btn_context_t *ctx = w->ctx;
    bool was_closed = false;

    /* Unlink from ctx->watchers before marking closed so ESP_TIMER_TASK stops seeing w. */
    lock_acquire(&ctx->lock);
    btn_watcher_t **cur = &ctx->watchers;
    while (*cur) {
        if (*cur == w) {
            *cur = w->next;
            w->next = NULL;
            if (ctx->watcher_count > 0) {
                ctx->watcher_count--;
            }
            break;
        }
        cur = &(*cur)->next;
    }
    lock_release(&ctx->lock);

    claw_lua_waker_handle_t wake = NULL;
    claw_lua_waker_handle_t old_waker = NULL;

    lock_acquire(&w->lock);
    was_closed = w->closed;
    w->closed = true;
    old_waker = w->waker;
    w->waker = NULL;
    if (w->waiting && old_waker) {
        wake = old_waker;
        claw_lua_waker_retain(wake);
    }
    lock_release(&w->lock);

    if (wake) {
        claw_lua_waker_wake(wake);
        claw_lua_waker_release(wake);
    }
    claw_lua_waker_release(old_waker);

    if (!was_closed) {
        sync_all_subscriptions(ctx);
    }
}

void btn_watcher_destroy(btn_watcher_t *w)
{
    if (!w) {
        return;
    }
    btn_watcher_close(w);
    lock_deinit(&w->lock);
    free(w->filter_devs);
    w->filter_devs = NULL;
    free(w->ring);
    w->ring = NULL;
    free(w);
}

bool btn_watcher_pop(btn_watcher_t *w, claw_button_event_t *out_event)
{
    if (!w || !out_event) {
        return false;
    }
    bool popped = false;
    lock_acquire(&w->lock);
    if (w->count > 0) {
        *out_event = w->ring[w->head];
        w->head = (w->head + 1U) % w->capacity;
        w->count--;
        popped = true;
    }
    lock_release(&w->lock);
    return popped;
}

void btn_watcher_stats(btn_watcher_t *w, claw_button_watcher_stats_t *out_stats)
{
    if (!w || !out_stats) {
        return;
    }
    lock_acquire(&w->lock);
    out_stats->queued = w->count;
    out_stats->capacity = w->capacity;
    out_stats->peak = w->peak;
    out_stats->dropped = w->dropped;
    lock_release(&w->lock);
}

claw_lua_wait_source_t btn_watcher_wait_source(btn_watcher_t *w)
{
    claw_lua_wait_source_t src = {
        .ops = w ? &s_watcher_wait_ops : NULL,
        .ctx = w,
    };
    return src;
}

bool btn_watcher_is_closed(btn_watcher_t *w)
{
    if (!w) {
        return true;
    }
    lock_acquire(&w->lock);
    bool closed = w->closed;
    lock_release(&w->lock);
    return closed;
}
