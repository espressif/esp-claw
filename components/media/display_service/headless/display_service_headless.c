/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_service.h"
#include "display_service_input.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "display_service_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "display_service";

#define DISPLAY_SERVICE_DEFAULT_BUFFER_LINES 40
#define DISPLAY_SERVICE_DEFAULT_TASK_PERIOD_MS 10
#define DISPLAY_SERVICE_MAX_SESSIONS 6
#define DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS 4
#define DISPLAY_SERVICE_LOCK_TIMEOUT_MS 1000
#define DISPLAY_SERVICE_US_PER_MS 1000
// RAW sessions always blit little-endian RGB565, whatever the LVGL color format is.
#define DISPLAY_SERVICE_RAW_BITS_PER_PIXEL 16
#define DISPLAY_SERVICE_RAW_BYTES_PER_PIXEL (DISPLAY_SERVICE_RAW_BITS_PER_PIXEL / 8)
#define DISPLAY_SERVICE_XRGB8888_BITS_PER_PIXEL 32

struct display_service_session_t {
    bool active;
    display_service_mode_t mode;
    uint32_t flags;
    display_service_session_cleanup_cb_t cleanup_cb;
    display_service_session_exit_request_cb_t exit_request_cb;
    void *user_ctx;
    char owner_name[DISPLAY_SERVICE_OWNER_NAME_LEN];
};

typedef struct {
    display_service_touch_observer_handle_t handle;
    display_service_touch_observer_cb_t cb;
    void *user_ctx;
} display_service_touch_observer_t;

typedef struct {
    bool started;
    SemaphoreHandle_t lock;
    display_service_info_t info;
    lv_display_t *display;
    lv_indev_t *touch_indev;
    void *draw_buf;
    lv_obj_t *idle_screen; // Initial blank screen, owned by the LVGL display.
    lv_obj_t *default_screen;
    lv_obj_t *raw_input_blocker;
    struct display_service_session_t *exclusive;
    struct display_service_session_t sessions[DISPLAY_SERVICE_MAX_SESSIONS];
    display_service_touch_snapshot_t touch_snapshot;
    display_service_input_t input;
    display_service_touch_observer_t touch_observers[DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS];
    display_service_touch_observer_handle_t last_observer_handle;
    display_service_state_observer_cb_t state_observer_cb;
    void *state_observer_user_ctx;
} display_service_state_t;

static display_service_state_t s_display;

static bool display_service_session_valid_unlocked(display_service_session_handle_t session)
{
    return session >= &s_display.sessions[0] && session < &s_display.sessions[DISPLAY_SERVICE_MAX_SESSIONS] && session->active;
}

static bool display_service_raw_active(void)
{
    return s_display.exclusive && s_display.exclusive->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW;
}

static bool display_service_has_sessions_locked(void)
{
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_SESSIONS; i++) {
        if (s_display.sessions[i].active) {
            return true;
        }
    }
    return false;
}

static uint32_t display_service_tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / DISPLAY_SERVICE_US_PER_MS);
}

static void display_service_notify_state_observer(display_service_state_event_t event)
{
    display_service_state_observer_cb_t cb = NULL;
    void *user_ctx = NULL;

    if (display_service_lock() == ESP_OK) {
        cb = s_display.state_observer_cb;
        user_ctx = s_display.state_observer_user_ctx;
        display_service_unlock();
    }
    if (cb) {
        cb(event, user_ctx);
    }
}

static void display_service_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
    // An active RAW session owns the panel; LVGL only renders into its draw buffer.
    if (!display_service_raw_active()) {
        lv_color_format_t format = lv_display_get_color_format(display);
        const display_service_raw_blit_t frame = {
            .x_start = area->x1, .y_start = area->y1, .x_end = area->x2 + 1, .y_end = area->y2 + 1, .frame_buffer = px_map,
            .stride_bytes = lv_draw_buf_width_to_stride((uint32_t)lv_area_get_width(area), format), .wait = true,
        };
        esp_err_t err = display_service_port_present(&frame, format);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "flush failed: %s", esp_err_to_name(err));
        }
    }
    lv_display_flush_ready(display);
}

static void display_service_cancel_pointer_indevs_locked(void)
{
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev != NULL; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_wait_release(indev);
        }
    }
}

static void display_service_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    display_service_touch_snapshot_t raw_snapshot = {0};

    struct display_service_session_t *session = s_display.exclusive;
    display_service_input_result_t result = {0};
    raw_snapshot.count = display_service_port_read_touch(raw_snapshot.points, DISPLAY_SERVICE_TOUCH_MAX_POINTS);
    if (raw_snapshot.count > DISPLAY_SERVICE_TOUCH_MAX_POINTS) {
        display_service_input_on_sample_error(&s_display.input, &result);
    } else {
        int32_t display_width = s_display.display != NULL ? lv_display_get_horizontal_resolution(s_display.display) : 0;
        int32_t display_height = s_display.display != NULL ? lv_display_get_vertical_resolution(s_display.display) : 0;
        bool exit_enabled = session != NULL && session->exit_request_cb != NULL;
        display_service_input_process(&s_display.input, exit_enabled, display_width, display_height,
                                      &raw_snapshot, &result);
    }
    if (result.request_exit) {
        /* Cancel any pressed app widget before LVGL sees the synthetic release frame. */
        display_service_cancel_pointer_indevs_locked();
    }

    s_display.touch_snapshot = result.snapshot;
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS; i++) {
        if (s_display.touch_observers[i].cb) {
            s_display.touch_observers[i].cb(&s_display.touch_snapshot, s_display.touch_observers[i].user_ctx);
        }
    }
    if (result.request_exit && session != NULL && session == s_display.exclusive &&
            session->active && session->exit_request_cb != NULL) {
        session->exit_request_cb(session, session->user_ctx);
    }

    if (!result.suppress_touch && result.snapshot.count > 0) {
        data->state = LV_INDEV_STATE_PRESSED;
        data->point.x = result.snapshot.points[0].x;
        data->point.y = result.snapshot.points[0].y;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static esp_err_t display_service_create_raw_input_blocker_locked(void)
{
    if (s_display.raw_input_blocker) {
        lv_obj_move_foreground(s_display.raw_input_blocker);
        return ESP_OK;
    }
    s_display.raw_input_blocker = lv_obj_create(lv_layer_top());
    if (!s_display.raw_input_blocker) {
        return ESP_ERR_NO_MEM;
    }
    lv_obj_remove_style_all(s_display.raw_input_blocker);
    lv_obj_set_size(s_display.raw_input_blocker, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(s_display.raw_input_blocker, LV_OBJ_FLAG_SCROLLABLE);
    // Keep RAW touches from reaching the underlying LVGL UI.
    lv_obj_add_flag(s_display.raw_input_blocker, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_update_layout(s_display.raw_input_blocker);
    return ESP_OK;
}

static void display_service_delete_raw_input_blocker_locked(void)
{
    if (s_display.raw_input_blocker) {
        lv_obj_delete(s_display.raw_input_blocker);
        s_display.raw_input_blocker = NULL;
    }
}

static void display_service_teardown(void)
{
    display_service_delete_raw_input_blocker_locked();
    if (s_display.touch_indev) {
        lv_indev_delete(s_display.touch_indev);
        s_display.touch_indev = NULL;
    }
    if (s_display.display) {
        lv_display_delete(s_display.display);
        s_display.display = NULL;
    }
    free(s_display.draw_buf);
    s_display.draw_buf = NULL;
    if (s_display.lock) {
        vSemaphoreDelete(s_display.lock);
        s_display.lock = NULL;
    }
    // Like the panel-backed service, stopping drops sessions, observers and the default screen.
    memset(&s_display, 0, sizeof(s_display));
}

esp_err_t display_service_start(const display_service_config_t *config)
{
    esp_err_t err = ESP_OK;
    uint32_t buffer_lines = config && config->buffer_lines ? config->buffer_lines : DISPLAY_SERVICE_DEFAULT_BUFFER_LINES;
    uint32_t task_period_ms = config && config->task_period_ms ? config->task_period_ms : DISPLAY_SERVICE_DEFAULT_TASK_PERIOD_MS;

    if (s_display.started) {
        return ESP_OK;
    }
    display_service_port_get_info(&s_display.info);
    if (s_display.info.width == 0 || s_display.info.height == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (buffer_lines > s_display.info.height) {
        return ESP_ERR_INVALID_ARG;
    }
    s_display.lock = xSemaphoreCreateRecursiveMutex();
    if (!s_display.lock) {
        return ESP_ERR_NO_MEM;
    }
    if (!lv_is_initialized()) {
        lv_init();
    }
    lv_tick_set_cb(display_service_tick_ms);

    lv_color_format_t format = s_display.info.bits_per_pixel == DISPLAY_SERVICE_XRGB8888_BITS_PER_PIXEL ? LV_COLOR_FORMAT_XRGB8888 : LV_COLOR_FORMAT_RGB565;
    size_t draw_buf_size = (size_t)lv_draw_buf_width_to_stride(s_display.info.width, format) * buffer_lines;
    s_display.draw_buf = malloc(draw_buf_size);
    s_display.display = s_display.draw_buf ? lv_display_create(s_display.info.width, s_display.info.height) : NULL;
    if (!s_display.display) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    lv_display_set_color_format(s_display.display, format);
    lv_display_set_flush_cb(s_display.display, display_service_flush_cb);
    lv_display_set_buffers(s_display.display, s_display.draw_buf, NULL, draw_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    s_display.idle_screen = lv_display_get_screen_active(s_display.display);
    if (s_display.info.touch_available) {
        s_display.touch_indev = lv_indev_create();
        if (!s_display.touch_indev) {
            err = ESP_ERR_NO_MEM;
            goto fail;
        }
        lv_indev_set_type(s_display.touch_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(s_display.touch_indev, s_display.display);
        lv_indev_set_read_cb(s_display.touch_indev, display_service_touch_read_cb);
    }
    err = display_service_port_start(task_period_ms);
    if (err != ESP_OK) {
        goto fail;
    }
    s_display.started = true;
    return ESP_OK;

fail:
    ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
    display_service_teardown();
    return err;
}

void display_service_stop(void)
{
    if (!s_display.started) {
        return;
    }
    // The driver takes the display lock itself, so stop it before tearing LVGL down.
    display_service_port_stop();
    display_service_teardown();
}

bool display_service_is_started(void)
{
    return s_display.started;
}

esp_err_t display_service_open(const display_service_session_config_t *config, display_service_session_handle_t *ret_session)
{
    struct display_service_session_t *session = NULL;
    esp_err_t err;

    if (!config || !ret_session || !config->owner_name || !config->owner_name[0] ||
            (config->mode != DISPLAY_SERVICE_MODE_SHARED_LVGL && config->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL &&
             config->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW)) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_session = NULL;
    err = display_service_start(&config->display_config);
    if (err != ESP_OK) {
        return err;
    }
    err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    bool exclusive = config->mode != DISPLAY_SERVICE_MODE_SHARED_LVGL;
    if (exclusive && s_display.exclusive) {
        display_service_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_SESSIONS && !session; i++) {
        if (!s_display.sessions[i].active) {
            session = &s_display.sessions[i];
        }
    }
    if (!session) {
        display_service_unlock();
        return ESP_ERR_NO_MEM;
    }
    if (config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        err = display_service_create_raw_input_blocker_locked();
        if (err != ESP_OK) {
            display_service_unlock();
            return err;
        }
    }
    *session = (struct display_service_session_t) {
        .active = true, .mode = config->mode, .flags = config->flags,
        .cleanup_cb = config->cleanup_cb, .exit_request_cb = config->exit_request_cb,
        .user_ctx = config->user_ctx,
    };
    strlcpy(session->owner_name, config->owner_name, sizeof(session->owner_name));
    if (exclusive) {
        s_display.exclusive = session;
        display_service_input_on_exclusive_enter(&s_display.input);
    }
    display_service_unlock();
    if (exclusive) {
        display_service_notify_state_observer(config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW ? DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_ENTERED :
                                              DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_ENTERED);
    }
    *ret_session = session;
    return ESP_OK;
}

esp_err_t display_service_close(display_service_session_handle_t session)
{
    if (!display_service_session_valid_unlocked(session)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    display_service_mode_t mode = session->mode;
    bool was_exclusive = s_display.exclusive == session;
    if (was_exclusive && display_service_input_on_exclusive_exit(&s_display.input)) {
        display_service_cancel_pointer_indevs_locked();
    }
    if (mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL) {
        if ((session->flags & DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE) && s_display.default_screen) {
            lv_screen_load(s_display.default_screen);
        }
        // Exclusive LVGL cleanup runs under the display lock, like the panel-backed service.
        if (session->cleanup_cb) {
            session->cleanup_cb(session, session->user_ctx);
        }
    } else if (mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        display_service_delete_raw_input_blocker_locked();
    }
    if (was_exclusive) {
        s_display.exclusive = NULL;
    }
    display_service_unlock();
    if (mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL && session->cleanup_cb) {
        session->cleanup_cb(session, session->user_ctx);
    }

    err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    memset(session, 0, sizeof(*session));
    bool should_stop = !display_service_has_sessions_locked();
    display_service_unlock();
    if (was_exclusive) {
        display_service_notify_state_observer(mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW ? DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_EXITED :
                                              DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_EXITED);
    }
    if (should_stop) {
        display_service_stop();
    }
    return ESP_OK;
}

bool display_service_session_is_valid(display_service_session_handle_t session)
{
    return display_service_session_valid_unlocked(session);
}

esp_err_t display_service_session_load_screen_locked(display_service_session_handle_t session, lv_obj_t *screen)
{
    if (!display_service_session_valid_unlocked(session) || !screen) {
        return ESP_ERR_INVALID_ARG;
    }
    if (session->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL || s_display.exclusive != session || !s_display.started) {
        return ESP_ERR_INVALID_STATE;
    }
    lv_screen_load(screen);
    return ESP_OK;
}

esp_err_t display_service_session_load_screen(display_service_session_handle_t session, lv_obj_t *screen)
{
    esp_err_t err = display_service_lock();

    if (err != ESP_OK) {
        return err;
    }
    err = display_service_session_load_screen_locked(session, screen);
    display_service_unlock();
    return err;
}

lv_display_t *display_service_session_display(display_service_session_handle_t session)
{
    return display_service_session_valid_unlocked(session) ? s_display.display : NULL;
}

esp_err_t display_service_session_get_info(display_service_session_handle_t session, display_service_info_t *info)
{
    if (!info) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    err = ESP_ERR_INVALID_ARG;
    if (display_service_session_valid_unlocked(session)) {
        *info = s_display.info;
        if (session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
            info->bits_per_pixel = DISPLAY_SERVICE_RAW_BITS_PER_PIXEL;
        }
        err = ESP_OK;
    }
    display_service_unlock();
    return err;
}

esp_err_t display_service_session_raw_blit(display_service_session_handle_t session, const display_service_raw_blit_t *blit)
{
    if (!display_service_session_valid_unlocked(session) || !blit || !blit->frame_buffer) {
        return ESP_ERR_INVALID_ARG;
    }
    if (session->mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (s_display.exclusive != session) {
        err = ESP_ERR_INVALID_STATE;
    } else if (blit->x_start < 0 || blit->y_start < 0 || blit->x_end <= blit->x_start || blit->y_end <= blit->y_start ||
               blit->x_end > s_display.info.width || blit->y_end > s_display.info.height) {
        err = ESP_ERR_INVALID_ARG;
    } else {
        display_service_raw_blit_t frame = *blit;
        size_t row_bytes = (size_t)(blit->x_end - blit->x_start) * DISPLAY_SERVICE_RAW_BYTES_PER_PIXEL;
        if (frame.stride_bytes == 0) {
            frame.stride_bytes = row_bytes;
        }
        err = frame.stride_bytes < row_bytes ? ESP_ERR_INVALID_ARG : display_service_port_present(&frame, LV_COLOR_FORMAT_RGB565);
    }
    display_service_unlock();
    return err;
}

/* The headless port presents copies, so it never lends switchable framebuffers (raw_frame_count stays 0). */
static esp_err_t display_service_raw_frame_check(display_service_session_handle_t session, const void *frame_buffer)
{
    if (!display_service_session_valid_unlocked(session) || !frame_buffer) {
        return ESP_ERR_INVALID_ARG;
    }
    return session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_STATE;
}

esp_err_t display_service_session_raw_frame_acquire(display_service_session_handle_t session,
                                                    display_service_raw_frame_t *frame)
{
    if (frame) {
        memset(frame, 0, sizeof(*frame));
    }
    return display_service_raw_frame_check(session, frame);
}

esp_err_t display_service_session_raw_frame_submit(display_service_session_handle_t session, void *frame_buffer)
{
    return display_service_raw_frame_check(session, frame_buffer);
}

esp_err_t display_service_session_get_touch_snapshot(display_service_session_handle_t session, display_service_touch_snapshot_t *snapshot)
{
    if (!snapshot) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!display_service_session_valid_unlocked(session)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!s_display.info.touch_available) {
        err = ESP_ERR_NOT_SUPPORTED;
    } else {
        *snapshot = s_display.touch_snapshot;
    }
    display_service_unlock();
    return err;
}

bool display_service_has_exclusive_session(void)
{
    return s_display.exclusive != NULL;
}

esp_err_t display_service_lock(void)
{
    if (!s_display.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    return xSemaphoreTakeRecursive(s_display.lock, pdMS_TO_TICKS(DISPLAY_SERVICE_LOCK_TIMEOUT_MS)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

void display_service_unlock(void)
{
    if (s_display.lock) {
        xSemaphoreGiveRecursive(s_display.lock);
    }
}

esp_err_t display_service_add_touch_observer(display_service_touch_observer_cb_t cb, void *user_ctx, display_service_touch_observer_handle_t *ret_handle)
{
    if (!cb || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID;
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    err = ESP_ERR_NO_MEM;
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS; i++) {
        display_service_touch_observer_t *observer = &s_display.touch_observers[i];
        if (!observer->cb) {
            // Monotonic handles keep a stale handle from removing a later registration.
            if (++s_display.last_observer_handle == DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID) {
                ++s_display.last_observer_handle;
            }
            *observer = (display_service_touch_observer_t) {
                .handle = s_display.last_observer_handle, .cb = cb, .user_ctx = user_ctx,
            };
            *ret_handle = observer->handle;
            err = ESP_OK;
            break;
        }
    }
    display_service_unlock();
    return err;
}

esp_err_t display_service_remove_touch_observer(display_service_touch_observer_handle_t handle)
{
    if (handle == DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = display_service_lock();
    if (err != ESP_OK) {
        return err;
    }
    err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS; i++) {
        if (s_display.touch_observers[i].cb && s_display.touch_observers[i].handle == handle) {
            memset(&s_display.touch_observers[i], 0, sizeof(s_display.touch_observers[i]));
            err = ESP_OK;
            break;
        }
    }
    display_service_unlock();
    return err;
}

esp_err_t display_service_set_state_observer(display_service_state_observer_cb_t cb, void *user_ctx)
{
    esp_err_t err = display_service_lock();

    if (err != ESP_OK) {
        return err;
    }
    s_display.state_observer_cb = cb;
    s_display.state_observer_user_ctx = user_ctx;
    display_service_unlock();
    return ESP_OK;
}

esp_err_t display_service_set_default_screen(lv_obj_t *screen)
{
    esp_err_t err = display_service_lock();

    if (err != ESP_OK) {
        return err;
    }
    display_service_set_default_screen_locked(screen);
    display_service_unlock();
    return ESP_OK;
}

void display_service_set_default_screen_locked(lv_obj_t *screen)
{
    // Keep LVGL on a live screen while the caller deletes the active default root.
    if (!screen && s_display.display && s_display.idle_screen && s_display.default_screen &&
            lv_display_get_screen_active(s_display.display) == s_display.default_screen) {
        lv_screen_load(s_display.idle_screen);
    }
    s_display.default_screen = screen;
}

lv_obj_t *display_service_default_screen(void)
{
    return s_display.default_screen;
}

static uint8_t s_headless_brightness = 80;

esp_err_t display_service_get_backlight(display_service_backlight_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (display_service_backlight_info_t) {
        .supported = true,
        .dimmable = true,
        .brightness = s_headless_brightness,
    };
    return ESP_OK;
}

esp_err_t display_service_set_brightness(uint8_t percent)
{
    if (percent < 1 || percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    s_headless_brightness = percent;
    return ESP_OK;
}
