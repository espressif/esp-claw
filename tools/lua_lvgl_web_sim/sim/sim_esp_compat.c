/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

#include <emscripten.h>
#include <lua.h>
#include "lvgl.h"

#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_paths.h"
#include "claw_restart.h"
#include "display_arbiter.h"
#include "display_service.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lv_eaf.h"

struct sim_semaphore {
    int count;
    bool mutex;
};

struct sim_esp_timer {
    esp_timer_cb_t callback;
    void *arg;
    uint64_t period_us;
    int64_t next_fire_us;
    bool active;
};

struct display_service_session_t {
    bool active;
    display_service_mode_t mode;
    uint32_t flags;
    display_service_session_cleanup_cb_t cleanup_cb;
    display_service_session_exit_request_cb_t exit_request_cb;
    void *user_ctx;
};

typedef struct {
    char *src;
    int32_t loop_count;
    bool loop_enabled;
    uint32_t frame_delay_ms;
    bool paused;
} sim_lv_eaf_state_t;

static display_arbiter_owner_t s_display_owner = DISPLAY_ARBITER_OWNER_NONE;
static esp_lcd_panel_io_callbacks_t s_io_callbacks;
static void *s_io_user_ctx;
static struct sim_esp_timer *s_timers[16];
static int s_timer_count;
static uint8_t *s_canvas_rgba;
static int s_canvas_width;
static int s_canvas_height;
static size_t s_canvas_rgba_size;
static struct display_service_session_t s_display_session;
static lv_display_t *s_display_service_display;
static lv_indev_t *s_display_service_input;
static void *s_display_service_draw_buf;
static size_t s_display_service_draw_buf_size;
static bool s_display_service_started;
static char s_claw_path_roots[CLAW_PATH_ROOT_MAX][256] = {
    "/storage",
    "/system",
};

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    default: return "ESP_ERR_UNKNOWN";
    }
}

display_arbiter_owner_t display_arbiter_get_owner(void)
{
    return s_display_owner;
}

esp_err_t claw_paths_set(claw_path_root_t root, const char *path)
{
    int written;

    if (root < 0 || root >= CLAW_PATH_ROOT_MAX || !path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    written = snprintf(s_claw_path_roots[root], sizeof(s_claw_path_roots[root]), "%s", path);
    return written > 0 && (size_t)written < sizeof(s_claw_path_roots[root]) ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

const char *claw_paths_get(claw_path_root_t root)
{
    if (root < 0 || root >= CLAW_PATH_ROOT_MAX || !s_claw_path_roots[root][0]) {
        return NULL;
    }
    return s_claw_path_roots[root];
}

esp_err_t claw_paths_join(claw_path_root_t root, const char *subpath, char *out, size_t out_size)
{
    const char *root_path = claw_paths_get(root);
    int written;

    if (!root_path || !out || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!subpath || !subpath[0]) {
        written = snprintf(out, out_size, "%s", root_path);
    } else {
        while (*subpath == '/' || *subpath == '\\') {
            subpath++;
        }
        written = snprintf(out, out_size, "%s/%s", root_path, subpath);
    }
    return written > 0 && (size_t)written < out_size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

esp_err_t claw_paths_get_space(claw_path_root_t root, uint64_t *total_bytes, uint64_t *free_bytes)
{
    const char *root_path = claw_paths_get(root);
    struct statvfs info;

    if (!root_path || !total_bytes || !free_bytes) {
        return ESP_ERR_INVALID_ARG;
    }
    if (statvfs(root_path, &info) != 0) {
        return ESP_FAIL;
    }
    *total_bytes = (uint64_t)info.f_blocks * info.f_frsize;
    *free_bytes = (uint64_t)info.f_bavail * info.f_frsize;
    return ESP_OK;
}

esp_err_t display_arbiter_acquire(display_arbiter_owner_t owner)
{
    if (s_display_owner != DISPLAY_ARBITER_OWNER_NONE && s_display_owner != owner) {
        return ESP_ERR_INVALID_STATE;
    }
    s_display_owner = owner;
    return ESP_OK;
}

esp_err_t display_arbiter_release(display_arbiter_owner_t owner)
{
    if (s_display_owner != owner) {
        return ESP_ERR_INVALID_STATE;
    }
    s_display_owner = DISPLAY_ARBITER_OWNER_NONE;
    return ESP_OK;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    struct sim_semaphore *sem = (struct sim_semaphore *)calloc(1, sizeof(*sem));
    if (sem) {
        sem->count = 1;
        sem->mutex = true;
    }
    return sem;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return (SemaphoreHandle_t)calloc(1, sizeof(struct sim_semaphore));
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)ticks;
    if (!sem || sem->count <= 0) {
        return pdFALSE;
    }
    sem->count--;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t sem)
{
    if (!sem) {
        return pdFALSE;
    }
    sem->count = sem->mutex ? 1 : sem->count + 1;
    return pdTRUE;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *high_task_woken)
{
    if (high_task_woken) {
        *high_task_woken = pdFALSE;
    }
    return xSemaphoreGive(sem);
}

int64_t esp_timer_get_time(void)
{
    return (int64_t)(emscripten_get_now() * 1000.0);
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out_handle)
{
    struct sim_esp_timer *timer;
    if (!args || !args->callback || !out_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    timer = (struct sim_esp_timer *)calloc(1, sizeof(*timer));
    if (!timer) {
        return ESP_ERR_NO_MEM;
    }
    timer->callback = args->callback;
    timer->arg = args->arg;
    *out_handle = timer;
    if (s_timer_count < (int)(sizeof(s_timers) / sizeof(s_timers[0]))) {
        s_timers[s_timer_count++] = timer;
    }
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t handle, uint64_t period_us)
{
    if (!handle || period_us == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->period_us = period_us;
    handle->next_fire_us = esp_timer_get_time() + (int64_t)period_us;
    handle->active = true;
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->active = false;
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < s_timer_count; i++) {
        if (s_timers[i] == handle) {
            memmove(&s_timers[i], &s_timers[i + 1], (size_t)(s_timer_count - i - 1) * sizeof(s_timers[0]));
            s_timer_count--;
            break;
        }
    }
    free(handle);
    return ESP_OK;
}

static void sim_pump_timers(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_timer_count; i++) {
        struct sim_esp_timer *timer = s_timers[i];
        if (!timer || !timer->active || now < timer->next_fire_us) {
            continue;
        }
        timer->callback(timer->arg);
        do {
            timer->next_fire_us += (int64_t)timer->period_us;
        } while (now >= timer->next_fire_us);
    }
}

static esp_err_t sim_ensure_canvas_rgba(int width, int height)
{
    size_t needed;
    uint8_t *next;

    if (width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    needed = (size_t)width * (size_t)height * 4u;
    if (s_canvas_rgba && s_canvas_width == width && s_canvas_height == height && s_canvas_rgba_size >= needed) {
        return ESP_OK;
    }

    next = (uint8_t *)realloc(s_canvas_rgba, needed);
    if (!next) {
        return ESP_ERR_NO_MEM;
    }

    s_canvas_rgba = next;
    s_canvas_width = width;
    s_canvas_height = height;
    s_canvas_rgba_size = needed;
    memset(s_canvas_rgba, 0, needed);
    return ESP_OK;
}

static void sim_copy_xrgb8888_to_rgba(int x, int y, int width, int height, const uint8_t *src)
{
    for (int row = 0; row < height; row++) {
        const uint8_t *src_row = src + (size_t)row * (size_t)width * 4u;
        uint8_t *dst = s_canvas_rgba + ((size_t)(y + row) * (size_t)s_canvas_width + (size_t)x) * 4u;

        for (int col = 0; col < width; col++) {
            dst[0] = src_row[2];
            dst[1] = src_row[1];
            dst[2] = src_row[0];
            dst[3] = 255;
            src_row += 4;
            dst += 4;
        }
    }
}

static int sim_canvas_current_width(void)
{
    int width = EM_ASM_INT({ return Module.canvas ? (Module.canvas.width | 0) : 0; });
    return width > 0 ? width : 800;
}

static int sim_canvas_current_height(void)
{
    int height = EM_ASM_INT({ return Module.canvas ? (Module.canvas.height | 0) : 0; });
    return height > 0 ? height : 480;
}

static void display_service_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
    esp_err_t err = esp_lcd_panel_draw_bitmap(NULL, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px_map);

    if (err != ESP_OK) {
        EM_ASM({ console.error("display_service flush failed"); });
    }
    lv_display_flush_ready(display);
}

static uint32_t sim_lvgl_tick(void)
{
    return (uint32_t)emscripten_get_now();
}

static void sim_lvgl_touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    esp_lcd_touch_point_data_t point = {0};
    uint8_t count = 0;
    esp_lcd_touch_read_data(NULL);
    esp_lcd_touch_get_data(NULL, &point, &count, 1);
    data->state = count ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (count) {
        data->point.x = point.x;
        data->point.y = point.y;
    }
}

esp_err_t display_service_start(const display_service_config_t *config)
{
    int width;
    int height;
    int buffer_lines;
    size_t draw_buf_size;
    void *draw_buf;

    if (s_display_service_started) {
        return ESP_OK;
    }
    if (!lv_is_initialized()) {
        lv_init();
    }

    lv_tick_set_cb(sim_lvgl_tick);
    width = sim_canvas_current_width();
    height = sim_canvas_current_height();
    buffer_lines = config && config->buffer_lines > 0 ? (int)config->buffer_lines : height;
    if (buffer_lines > height) {
        buffer_lines = height;
    }
    draw_buf_size = (size_t)width * (size_t)buffer_lines * 4u;
    draw_buf = malloc(draw_buf_size);
    if (!draw_buf) {
        return ESP_ERR_NO_MEM;
    }

    s_display_service_display = lv_display_create(width, height);
    if (!s_display_service_display) {
        free(draw_buf);
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(s_display_service_display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_flush_cb(s_display_service_display, display_service_flush_cb);
    lv_display_set_buffers(s_display_service_display, draw_buf, NULL, draw_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    s_display_service_draw_buf = draw_buf;
    s_display_service_draw_buf_size = draw_buf_size;
    s_display_service_input = lv_indev_create();
    if (!s_display_service_input) {
        display_service_stop();
        return ESP_ERR_NO_MEM;
    }
    lv_indev_set_type(s_display_service_input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(s_display_service_input, s_display_service_display);
    lv_indev_set_read_cb(s_display_service_input, sim_lvgl_touch_read);
    s_display_service_started = true;
    return ESP_OK;
}

void display_service_stop(void)
{
    if (s_display_session.active) {
        (void)display_service_close(&s_display_session);
    }
    if (s_display_service_input) {
        lv_indev_delete(s_display_service_input);
        s_display_service_input = NULL;
    }
    if (s_display_service_display) {
        lv_display_delete(s_display_service_display);
        s_display_service_display = NULL;
    }
    free(s_display_service_draw_buf);
    s_display_service_draw_buf = NULL;
    s_display_service_draw_buf_size = 0;
    s_display_service_started = false;
}

bool display_service_is_started(void)
{
    return s_display_service_started;
}

esp_err_t display_service_open(const display_service_session_config_t *config, display_service_session_handle_t *ret_session)
{
    esp_err_t err;

    if (!config || !ret_session) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_display_session.active) {
        return ESP_ERR_INVALID_STATE;
    }
    /* RAW owns the canvas without creating an LVGL display or timer. */
    if (config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        display_service_stop();
        err = sim_ensure_canvas_rgba(sim_canvas_current_width(), sim_canvas_current_height());
    } else {
        err = display_service_start(&config->display_config);
    }
    if (err != ESP_OK) {
        return err;
    }
    memset(&s_display_session, 0, sizeof(s_display_session));
    EM_ASM({ Module.__lvglCanvas = null; });
    s_display_session.active = true;
    s_display_session.mode = config->mode;
    s_display_session.flags = config->flags;
    s_display_session.cleanup_cb = config->cleanup_cb;
    s_display_session.exit_request_cb = config->exit_request_cb;
    s_display_session.user_ctx = config->user_ctx;
    *ret_session = &s_display_session;
    return ESP_OK;
}

esp_err_t display_service_close(display_service_session_handle_t session)
{
    display_service_session_cleanup_cb_t cleanup_cb;
    void *user_ctx;

    if (session != &s_display_session || !s_display_session.active) {
        return ESP_ERR_INVALID_ARG;
    }
    cleanup_cb = s_display_session.cleanup_cb;
    user_ctx = s_display_session.user_ctx;
    if (cleanup_cb) {
        cleanup_cb(session, user_ctx);
    }
    memset(&s_display_session, 0, sizeof(s_display_session));
    return ESP_OK;
}

bool display_service_session_is_valid(display_service_session_handle_t session)
{
    return session == &s_display_session && s_display_session.active;
}

lv_display_t *display_service_session_display(display_service_session_handle_t session)
{
    return display_service_session_is_valid(session) && session->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW ? s_display_service_display : NULL;
}

esp_err_t display_service_session_load_screen_locked(display_service_session_handle_t session, lv_obj_t *screen)
{
    if (!display_service_session_display(session) || !screen) {
        return ESP_ERR_INVALID_ARG;
    }
    lv_screen_load(screen);
    return ESP_OK;
}

esp_err_t display_service_session_load_screen(display_service_session_handle_t session, lv_obj_t *screen)
{
    return display_service_session_load_screen_locked(session, screen);
}

bool display_service_has_exclusive_session(void)
{
    return s_display_session.active &&
           (s_display_session.mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL ||
            s_display_session.mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW);
}

esp_err_t display_service_lock(void)
{
    return ESP_OK;
}

void display_service_unlock(void)
{
}

static sim_lv_eaf_state_t *sim_lv_eaf_state(lv_obj_t *obj)
{
    return obj ? (sim_lv_eaf_state_t *)lv_obj_get_user_data(obj) : NULL;
}

static void sim_lv_eaf_delete_cb(lv_event_t *event)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(event);
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);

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
    sim_lv_eaf_state_t *state;

    if (!obj) {
        return NULL;
    }
    state = (sim_lv_eaf_state_t *)calloc(1, sizeof(*state));
    if (!state) {
        lv_obj_delete(obj);
        return NULL;
    }
    state->loop_count = -1;
    state->loop_enabled = true;
    state->frame_delay_ms = 100;
    lv_obj_set_user_data(obj, state);
    lv_obj_add_event_cb(obj, sim_lv_eaf_delete_cb, LV_EVENT_DELETE, NULL);
    return obj;
}

void lv_eaf_set_src(lv_obj_t *obj, const char *src)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    char *copy = NULL;

    if (!state) {
        return;
    }
    if (src) {
        size_t len = strlen(src) + 1;
        copy = (char *)malloc(len);
        if (!copy) {
            return;
        }
        memcpy(copy, src, len);
    }
    free(state->src);
    state->src = copy;
}

void lv_eaf_set_src_data(lv_obj_t *obj, const void *data, size_t size)
{
    (void)data;
    (void)size;
    lv_eaf_set_src(obj, "<src_data>");
}

void lv_eaf_restart(lv_obj_t *obj)
{
    (void)obj;
}

void lv_eaf_pause(lv_obj_t *obj)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    if (state) {
        state->paused = true;
    }
}

void lv_eaf_resume(lv_obj_t *obj)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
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
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    if (state) {
        state->loop_count = count;
    }
}

int32_t lv_eaf_get_loop_count(lv_obj_t *obj)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    return state ? state->loop_count : -1;
}

void lv_eaf_set_loop_enabled(lv_obj_t *obj, bool enabled)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    if (state) {
        state->loop_enabled = enabled;
    }
}

bool lv_eaf_get_loop_enabled(lv_obj_t *obj)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    return state ? state->loop_enabled : false;
}

void lv_eaf_set_frame_delay(lv_obj_t *obj, uint32_t delay_ms)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    if (state) {
        state->frame_delay_ms = delay_ms;
    }
}

uint32_t lv_eaf_get_frame_delay(lv_obj_t *obj)
{
    sim_lv_eaf_state_t *state = sim_lv_eaf_state(obj);
    return state ? state->frame_delay_ms : 0;
}

void sim_esp_compat_pump_once(void)
{
    sim_pump_timers();
    if (lv_is_initialized()) {
        (void)lv_timer_handler();
    }
}

BaseType_t xTaskCreate(TaskFunction_t task,
                       const char *name,
                       uint32_t stack_depth,
                       void *arg,
                       UBaseType_t priority,
                       TaskHandle_t *out_handle)
{
    (void)task;
    (void)name;
    (void)stack_depth;
    (void)arg;
    (void)priority;
    if (out_handle) {
        *out_handle = NULL;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks)
{
    sim_esp_compat_pump_once();
    if (ticks > 0) {
        emscripten_sleep((unsigned int)ticks);
    }
    sim_esp_compat_pump_once();
}

void vTaskDelete(TaskHandle_t task)
{
    (void)task;
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    /* Asyncify resumes the same logical task on the browser thread. */
    static char main_task;
    return &main_task;
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks_to_wait)
{
    (void)clear_on_exit;
    (void)ticks_to_wait;
    return 1;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
}

esp_err_t esp_lcd_panel_io_register_event_callbacks(esp_lcd_panel_io_handle_t io,
                                                    const esp_lcd_panel_io_callbacks_t *callbacks,
                                                    void *user_ctx)
{
    (void)io;
    if (callbacks) {
        s_io_callbacks = *callbacks;
    } else {
        memset(&s_io_callbacks, 0, sizeof(s_io_callbacks));
    }
    s_io_user_ctx = user_ctx;
    return ESP_OK;
}

static void sim_present_rgba(int x_start, int y_start, int width, int height, double convert_ms)
{
    EM_ASM({
        const perfNow = (typeof performance !== 'undefined' && performance.now) ?
            () => performance.now() :
            () => Date.now();
        const canvas = Module.canvas;
        const ctx = canvas.getContext('2d');
        const cw = canvas.width | 0;
        const ch = canvas.height | 0;
        const x = $0;
        const y = $1;
        const w = $2;
        const h = $3;
        const framePtr = $4;
        const convertMs = $5;
        if (!Module.__lvglPerf) {
            const now = perfNow();
            Module.__lvglPerf = {};
            if (typeof window !== 'undefined') {
                window.__lvglPerf = Module.__lvglPerf;
            }
            Module.__lvglPerf.flushCalls = 0;
            Module.__lvglPerf.flushPixels = 0;
            Module.__lvglPerf.convertMs = 0;
            Module.__lvglPerf.copyMs = 0;
            Module.__lvglPerf.rafFrames = 0;
            Module.__lvglPerf.putMs = 0;
            Module.__lvglPerf.presentPixels = 0;
            Module.__lvglPerf.lastFps = 0;
            Module.__lvglPerf.lastFrameMs = 0;
            Module.__lvglPerf.resetAt = now;
            Module.__lvglPerf.logAt = now;
            Module.__lvglPerf.logFrames = 0;
            Module.__lvglPerf.logConvertMs = 0;
            Module.__lvglPerf.logCopyMs = 0;
            Module.__lvglPerf.logPutMs = 0;
            Module.__lvglPerf.logPixels = 0;
            canvas.dataset.lvglPerf = JSON.stringify(Module.__lvglPerf);
        }
        const perf = Module.__lvglPerf;
        if (!Module.__lvglCanvas || Module.__lvglCanvas.w !== cw || Module.__lvglCanvas.h !== ch) {
            const image = ctx.createImageData(cw, ch);
            Module.__lvglCanvas = {};
            Module.__lvglCanvas.w = cw;
            Module.__lvglCanvas.h = ch;
            Module.__lvglCanvas.image = image;
            Module.__lvglCanvas.dirty = null;
            Module.__lvglCanvas.pending = false;
        }
        const target = Module.__lvglCanvas;
        // Copy while the C buffer is alive; RAF only reads JS-owned pixels.
        const copyStart = perfNow();
        for (let row = 0; row < h; row++) {
            const offset = ((y + row) * cw + x) * 4;
            target.image.data.set(HEAPU8.subarray(framePtr + offset, framePtr + offset + w * 4), offset);
        }
        const copyMs = perfNow() - copyStart;
        perf.copyMs += copyMs;
        perf.logCopyMs += copyMs;
        perf.flushCalls++;
        perf.flushPixels += w * h;
        perf.convertMs += convertMs;
        perf.logConvertMs += convertMs;
        const x2 = x + w;
        const y2 = y + h;
        if (target.dirty) {
            target.dirty.x1 = Math.min(target.dirty.x1, x);
            target.dirty.y1 = Math.min(target.dirty.y1, y);
            target.dirty.x2 = Math.max(target.dirty.x2, x2);
            target.dirty.y2 = Math.max(target.dirty.y2, y2);
        } else {
            target.dirty = {};
            target.dirty.x1 = x;
            target.dirty.y1 = y;
            target.dirty.x2 = x2;
            target.dirty.y2 = y2;
        }
        if (!target.pending) {
            target.pending = true;
            requestAnimationFrame(() => {
                if (Module.__lvglCanvas !== target) return;
                target.pending = false;
                const d = target.dirty;
                target.dirty = null;
                if (!d) return;
                const dx = Math.max(0, d.x1 | 0);
                const dy = Math.max(0, d.y1 | 0);
                const dw = Math.min(target.w, d.x2 | 0) - dx;
                const dh = Math.min(target.h, d.y2 | 0) - dy;
                if (dw > 0 && dh > 0) {
                    const putStart = perfNow();
                    ctx.putImageData(target.image, 0, 0, dx, dy, dw, dh);
                    const putMs = perfNow() - putStart;
                    perf.putMs += putMs;
                    perf.presentPixels += dw * dh;
                    perf.rafFrames++;
                    perf.logFrames++;
                    perf.logPutMs += putMs;
                    perf.logPixels += dw * dh;
                    const now = perfNow();
                    const elapsed = now - perf.logAt;
                    if (elapsed >= 1000) {
                        perf.lastFps = perf.logFrames * 1000 / elapsed;
                        perf.lastFrameMs = elapsed / perf.logFrames;
                        if (Module.__lvglPerfLog || new URLSearchParams(location.search).get('perf') === '1') {
                            const msg = `[perf] fps=${perf.lastFps.toFixed(1)} frame=${perf.lastFrameMs.toFixed(2)}ms ` +
                                `convert=${(perf.logConvertMs / perf.logFrames).toFixed(2)}ms ` +
                                `copy=${(perf.logCopyMs / perf.logFrames).toFixed(2)}ms ` +
                                `put=${(perf.logPutMs / perf.logFrames).toFixed(2)}ms ` +
                                `pixels=${Math.round(perf.logPixels / perf.logFrames)}`;
                            if (Module.print) Module.print(msg);
                            else console.log(msg);
                        }
                        perf.logAt = now;
                        perf.logFrames = 0;
                        perf.logConvertMs = 0;
                        perf.logCopyMs = 0;
                        perf.logPutMs = 0;
                        perf.logPixels = 0;
                    }
                    canvas.dataset.lvglPerf = JSON.stringify(perf);
                }
            });
        }
    }, x_start, y_start, width, height, s_canvas_rgba, convert_ms);
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel,
                                    int x_start,
                                    int y_start,
                                    int x_end,
                                    int y_end,
                                    const void *color_data)
{
    (void)panel;
    int width = x_end - x_start;
    int height = y_end - y_start;
    int canvas_width;
    int canvas_height;
    double convert_start;
    double convert_ms;
    esp_err_t err;

    if (!color_data || width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    canvas_width = EM_ASM_INT({ return Module.canvas ? (Module.canvas.width | 0) : 0; });
    canvas_height = EM_ASM_INT({ return Module.canvas ? (Module.canvas.height | 0) : 0; });
    err = sim_ensure_canvas_rgba(canvas_width, canvas_height);
    if (err != ESP_OK) {
        return err;
    }
    if (x_start < 0 || y_start < 0 || x_end > canvas_width || y_end > canvas_height) {
        return ESP_ERR_INVALID_ARG;
    }

    convert_start = emscripten_get_now();
    sim_copy_xrgb8888_to_rgba(x_start, y_start, width, height, (const uint8_t *)color_data);
    convert_ms = emscripten_get_now() - convert_start;

    sim_present_rgba(x_start, y_start, width, height, convert_ms);
    if (s_io_callbacks.on_color_trans_done) {
        esp_lcd_panel_io_event_data_t edata = {0};
        s_io_callbacks.on_color_trans_done(NULL, &edata, s_io_user_ctx);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_touch_read_data(esp_lcd_touch_handle_t tp)
{
    (void)tp;
    EM_ASM({
        if (Module.__takeTouchEvent) {
            Module.__takeTouchEvent();
        }
    });
    return ESP_OK;
}

esp_err_t esp_lcd_touch_get_data(esp_lcd_touch_handle_t tp,
                                 esp_lcd_touch_point_data_t *point,
                                 uint8_t *point_count,
                                 uint8_t max_point_count)
{
    (void)tp;
    if (!point || !point_count || max_point_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int pressed = EM_ASM_INT({ return Module.__touchState && Module.__touchState.pressed ? 1 : 0; });
    if (!pressed) {
        *point_count = 0;
        return ESP_OK;
    }
    point[0].x = (uint16_t)EM_ASM_INT({ return Module.__touchState.x | 0; });
    point[0].y = (uint16_t)EM_ASM_INT({ return Module.__touchState.y | 0; });
    point[0].strength = 1;
    *point_count = 1;
    return ESP_OK;
}

esp_err_t claw_lua_runtime_register_module(claw_lua_runtime_handle_t runtime, const char *name,
                                          lua_CFunction openf, void *ctx, void (*delete_ctx)(void *))
{
    (void)runtime; (void)name; (void)openf; (void)ctx; (void)delete_ctx;
    return ESP_OK;
}

// The simulator never binds a restart scheduler, so storage.format_data() is not exposed.
esp_err_t claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                         claw_restart_commit_fn_t commit, void *ctx)
{
    (void)handle; (void)delay_ms; (void)reason; (void)commit; (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}

void *claw_lua_module_context(lua_State *L, const char *name)
{
    (void)L; (void)name;
    return NULL;
}

esp_err_t claw_lua_runtime_register_cleanup(claw_lua_runtime_handle_t runtime, void (*cleanup)(lua_State *L))
{
    (void)runtime; (void)cleanup;
    return ESP_OK;
}

// Browser LVGL has one active display on the Asyncify thread.
struct claw_lua_ipc_t { unsigned signals; };
static struct claw_lua_ipc_t sim_ui_endpoint;
claw_lua_ipc_handle_t claw_lua_ipc_self(lua_State *L) { (void)L; return &sim_ui_endpoint; }
void claw_lua_ipc_retain(claw_lua_ipc_handle_t e) { (void)e; }
void claw_lua_ipc_release(claw_lua_ipc_handle_t e) { (void)e; }
void claw_lua_ipc_signal(claw_lua_ipc_handle_t e, unsigned bits) { if (e) e->signals |= bits; }
void claw_lua_ipc_clear_signal(claw_lua_ipc_handle_t e, unsigned bits) { if (e) e->signals &= ~bits; }
bool claw_lua_ipc_background(lua_State *L) { (void)L; return false; }
uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t ms) { (void)L; return ms; }
int sim_ipc_lvgl_ready(lua_State *L)
{
    sim_esp_compat_pump_once();
    lua_pushboolean(L, (sim_ui_endpoint.signals & CLAW_IPC_LVGL) != 0);
    return 1;
}

const char *claw_lua_runtime_job_id(lua_State *L)
{
    (void)L;
    return "sim0001";
}

bool display_service_session_is_active(display_service_session_handle_t session) { return display_service_session_is_valid(session); }

esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t runtime, const char *id_or_name,
                                  const claw_execution_context_t *context)
{
    (void)runtime; (void)context;
    if (!id_or_name || !id_or_name[0]) return ESP_ERR_INVALID_ARG;
    EM_ASM({ Module.__stopRequested = true; });
    return ESP_OK;
}

esp_err_t display_service_session_get_info(display_service_session_handle_t session, display_service_info_t *info)
{
    if (!display_service_session_is_valid(session) || !info) return ESP_ERR_INVALID_ARG;
    *info = (display_service_info_t) {
        .width = sim_canvas_current_width(), .height = sim_canvas_current_height(),
        .bits_per_pixel = session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW ? 16 : 32,
        .panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_RGB, .touch_available = true,
    };
    return ESP_OK;
}

esp_err_t display_service_session_raw_blit(display_service_session_handle_t session, const display_service_raw_blit_t *blit)
{
    if (!display_service_session_is_valid(session) || session->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) return ESP_ERR_INVALID_STATE;
    if (!blit || !blit->frame_buffer || blit->x_start < 0 || blit->y_start < 0 ||
        blit->x_end > s_canvas_width || blit->y_end > s_canvas_height ||
        blit->x_end <= blit->x_start || blit->y_end <= blit->y_start) return ESP_ERR_INVALID_ARG;
    int width = blit->x_end - blit->x_start, height = blit->y_end - blit->y_start;
    size_t stride = blit->stride_bytes ? blit->stride_bytes : (size_t)width * 2;
    if (stride < (size_t)width * 2 || stride > SIZE_MAX / (size_t)height) return ESP_ERR_INVALID_SIZE;
    double start = emscripten_get_now();
    for (int y = 0; y < height; ++y) {
        const uint8_t *src = (const uint8_t *)blit->frame_buffer + (size_t)y * stride;
        uint8_t *dst = s_canvas_rgba + ((size_t)(blit->y_start + y) * s_canvas_width + blit->x_start) * 4;
        for (int x = 0; x < width; ++x, src += 2, dst += 4) {
            uint16_t pixel = src[0] | ((uint16_t)src[1] << 8);
            unsigned red = pixel >> 11, green = (pixel >> 5) & 63, blue = pixel & 31;
            dst[0] = (red << 3) | (red >> 2);
            dst[1] = (green << 2) | (green >> 4);
            dst[2] = (blue << 3) | (blue >> 2);
            dst[3] = 255;
        }
    }
    sim_present_rgba(blit->x_start, blit->y_start, width, height, emscripten_get_now() - start);
    return ESP_OK;
}

esp_err_t display_service_session_get_touch_snapshot(display_service_session_handle_t session, display_service_touch_snapshot_t *snapshot)
{
    if (!display_service_session_is_valid(session) || !snapshot) return ESP_ERR_INVALID_ARG;
    memset(snapshot, 0, sizeof(*snapshot));
    esp_lcd_touch_read_data(NULL);
    if (EM_ASM_INT({ return Module.__touchState && Module.__touchState.pressed ? 1 : 0; })) {
        snapshot->count = 1;
        snapshot->points[0].x = EM_ASM_INT({ return Math.max(0, Math.min(Module.canvas.width - 1, Module.__touchState.x | 0)); });
        snapshot->points[0].y = EM_ASM_INT({ return Math.max(0, Math.min(Module.canvas.height - 1, Module.__touchState.y | 0)); });
    }
    return ESP_OK;
}
