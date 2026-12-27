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
#include <lauxlib.h>
#include "lvgl.h"

#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_paths.h"
#include "claw_restart.h"
#include "display_arbiter.h"
#include "display_presenter.h"
#include "display_service.h"
#include "display_service_port.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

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

static display_arbiter_owner_t s_display_owner = DISPLAY_ARBITER_OWNER_NONE;
static struct sim_esp_timer *s_timers[16];
static int s_timer_count;
static uint8_t *s_canvas_rgba;
static int s_canvas_width;
static int s_canvas_height;
static size_t s_canvas_rgba_size;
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
    case ESP_ERR_INVALID_RESPONSE: return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_NOT_FINISHED: return "ESP_ERR_NOT_FINISHED";
    case ESP_ERR_NOT_ALLOWED: return "ESP_ERR_NOT_ALLOWED";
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

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    return (SemaphoreHandle_t)calloc(1, sizeof(struct sim_semaphore));
}

/* The browser runs one logical task, so a recursive take always nests; count is the depth. */
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)ticks;
    if (!sem) {
        return pdFALSE;
    }
    sem->count++;
    return pdTRUE;
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t sem)
{
    if (!sem || sem->count <= 0) {
        return pdFALSE;
    }
    sem->count--;
    return pdTRUE;
}

void vSemaphoreDelete(SemaphoreHandle_t sem)
{
    free(sem);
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

static void sim_copy_xrgb8888_to_rgba(int x, int y, int width, int height, const uint8_t *src, size_t stride)
{
    for (int row = 0; row < height; row++) {
        const uint8_t *src_row = src + (size_t)row * stride;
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

// The simulator never binds a restart scheduler, so storage.format_data() is not exposed.
esp_err_t claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                         claw_restart_commit_fn_t commit, void *ctx)
{
    (void)handle; (void)delay_ms; (void)reason; (void)commit; (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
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
unsigned claw_lua_ipc_ready(claw_lua_ipc_handle_t e, unsigned mask) { return e ? (e->signals & mask) : 0; }
esp_err_t claw_lua_ipc_send_lease(claw_lua_ipc_handle_t e, claw_ipc_lease_t lease) { (void)e; (void)lease; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t claw_lua_ipc_recv_lease(claw_lua_ipc_handle_t e, const void *type, claw_ipc_lease_t *lease) { (void)e; (void)type; if (lease) memset(lease, 0, sizeof(*lease)); return ESP_ERR_NOT_SUPPORTED; }
claw_lua_ipc_handle_t claw_lua_ipc_check_sender(lua_State *L, int index) { (void)index; luaL_error(L, "image IPC transfer is not supported in Web simulator"); return NULL; }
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

esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t runtime, claw_lua_job_selector_t kind, const char *key,
                                  const claw_execution_context_t *context, claw_lua_job_snapshot_t *out_snapshot)
{
    (void)runtime; (void)kind; (void)context;
    if (!key || !key[0]) return ESP_ERR_INVALID_ARG;
    if (out_snapshot) {
        memset(out_snapshot, 0, sizeof(*out_snapshot));
    }
    EM_ASM({ Module.__stopRequested = true; });
    return ESP_OK;
}

static int s_port_width;
static int s_port_height;

void display_service_port_get_info(display_service_info_t *info)
{
    s_port_width = sim_canvas_current_width();
    s_port_height = sim_canvas_current_height();
    *info = (display_service_info_t) {
        .width = (uint16_t)s_port_width, .height = (uint16_t)s_port_height, .bits_per_pixel = 32,
        .panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_RGB, .touch_available = true,
    };
}

/* sim_esp_compat_pump_once() drives lv_timer_handler() from vTaskDelay() on the browser thread. */
esp_err_t display_service_port_start(uint32_t task_period_ms)
{
    (void)task_period_ms;
    EM_ASM({ Module.__lvglCanvas = null; });
    return sim_ensure_canvas_rgba(s_port_width, s_port_height);
}

void display_service_port_stop(void)
{
    free(s_canvas_rgba);
    s_canvas_rgba = NULL;
    s_canvas_width = 0;
    s_canvas_height = 0;
    s_canvas_rgba_size = 0;
    sim_ui_endpoint.signals = 0;
}

esp_err_t display_service_port_present(const display_service_raw_blit_t *frame, lv_color_format_t format)
{
    int width = frame->x_end - frame->x_start;
    int height = frame->y_end - frame->y_start;

    if (frame->x_start < 0 || frame->y_start < 0 || frame->x_end > s_canvas_width || frame->y_end > s_canvas_height || width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    double start = emscripten_get_now();
    if (format == LV_COLOR_FORMAT_XRGB8888) {
        sim_copy_xrgb8888_to_rgba(frame->x_start, frame->y_start, width, height, (const uint8_t *)frame->frame_buffer, frame->stride_bytes);
    } else if (format == LV_COLOR_FORMAT_RGB565) {
        for (int y = 0; y < height; ++y) {
            const uint8_t *src = (const uint8_t *)frame->frame_buffer + (size_t)y * frame->stride_bytes;
            uint8_t *dst = s_canvas_rgba + ((size_t)(frame->y_start + y) * s_canvas_width + frame->x_start) * 4;
            for (int x = 0; x < width; ++x, src += 2, dst += 4) {
                uint16_t pixel = src[0] | ((uint16_t)src[1] << 8);
                unsigned red = pixel >> 11, green = (pixel >> 5) & 63, blue = pixel & 31;
                dst[0] = (red << 3) | (red >> 2);
                dst[1] = (green << 2) | (green >> 4);
                dst[2] = (blue << 3) | (blue >> 2);
                dst[3] = 255;
            }
        }
    } else {
        return ESP_ERR_NOT_SUPPORTED;
    }
    sim_present_rgba(frame->x_start, frame->y_start, width, height, emscripten_get_now() - start);
    return ESP_OK;
}

/* The browser build is single-threaded, so displays always present inline. */
esp_err_t display_presenter_create(display_service_session_handle_t session, display_presenter_handle_t *ret_presenter)
{
    (void)session;
    if (ret_presenter) *ret_presenter = NULL;
    return ESP_ERR_NOT_SUPPORTED;
}

void display_presenter_delete(display_presenter_handle_t presenter)
{
    (void)presenter;
}

esp_err_t display_presenter_submit(display_presenter_handle_t presenter, const display_service_raw_blit_t *blits, size_t count)
{
    (void)presenter;
    (void)blits;
    (void)count;
    return ESP_ERR_NOT_SUPPORTED;
}

uint8_t display_service_port_read_touch(display_service_touch_point_t *points, uint8_t max_points)
{
    EM_ASM({
        if (Module.__takeTouchEvent) {
            Module.__takeTouchEvent();
        }
    });
    if (max_points == 0 || !EM_ASM_INT({ return Module.__touchState && Module.__touchState.pressed ? 1 : 0; })) {
        return 0;
    }
    points[0] = (display_service_touch_point_t) {
        .x = EM_ASM_INT({ return Math.max(0, Math.min(Module.canvas.width - 1, Module.__touchState.x | 0)); }),
        .y = EM_ASM_INT({ return Math.max(0, Math.min(Module.canvas.height - 1, Module.__touchState.y | 0)); }),
    };
    return 1;
}
