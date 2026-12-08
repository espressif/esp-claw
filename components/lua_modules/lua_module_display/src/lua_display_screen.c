/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_screen.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_module.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_display_context.h"
#include "lua_display_mesh.h"
#include "lua_display_paint.h"
#include "lua_display_path.h"
#include "lua_display_profile.h"
#include "lua_display_surface.h"
#include "lua_display_text.h"
#include "lua_image.h"

#define SCREEN_WAIT_SLICE_MS 10
#define SCREEN_RESUME_POLL_MS 20
#define SCREEN_FRAMEBUFFERS 2 /* display_create() falls back to one when the second does not fit */
#define US_PER_MS 1000
#define SCREEN_NAME_LIST_MAX 32

static const char *const s_event_names[] = {
    [LUA_DISPLAY_EVENT_DOWN] = "down", [LUA_DISPLAY_EVENT_MOVE] = "move", [LUA_DISPLAY_EVENT_UP] = "up",
    [LUA_DISPLAY_EVENT_TAP] = "tap", [LUA_DISPLAY_EVENT_SWIPE] = "swipe",
};

lua_display_screen_t *lua_display_check_screen(lua_State *L)
{
    lua_display_screen_t *screen = luaL_checkudata(L, 1, LUA_DISPLAY_SCREEN_MT);
    if (screen->handle == NULL) {
        luaL_error(L, "display screen is closed");
    }
    return screen;
}

void lua_display_check_open_args(lua_State *L)
{
    if (lua_gettop(L) != 0) {
        luaL_error(L, "display.open() takes no arguments");
    }
}

esp_err_t lua_display_screen_start(lua_display_screen_t *screen, display_service_session_handle_t session)
{
    display_service_info_t info = {0};
    esp_err_t err = display_service_session_get_info(session, &info);
    if (err == ESP_OK && info.bits_per_pixel != 16 && info.bits_per_pixel != 24) {
        err = ESP_ERR_NOT_SUPPORTED;
    }
    if (err == ESP_OK) {
        err = display_create(&(display_config_t) {
            .session = session, .info = info, .framebuffer_count = SCREEN_FRAMEBUFFERS,
            .pixel_format = info.bits_per_pixel == 16 ? DISPLAY_PIXEL_FORMAT_RGB565 : DISPLAY_PIXEL_FORMAT_RGB888,
        }, &screen->handle);
    }
    if (err == ESP_OK) {
        err = lua_display_input_create(info.width, info.height, info.touch_available, &screen->input);
        if (err != ESP_OK && display_delete(screen->handle) == ESP_OK) {
            screen->handle = NULL;
        }
        return err;
    }
    esp_err_t close_err = display_service_close(session);
    if (close_err != ESP_OK) {
        screen->pending_session = session;
    }
    return err;
}

esp_err_t lua_display_screen_stop(lua_display_screen_t *screen)
{
    lua_display_input_delete(screen->input);
    screen->input = NULL;
    if (screen->handle != NULL) {
        esp_err_t err = display_delete(screen->handle);
        if (err != ESP_OK) {
            return err;
        }
        screen->handle = NULL;
    }
    if (screen->pending_session != NULL) {
        if (display_service_session_is_valid(screen->pending_session)) {
            esp_err_t err = display_service_close(screen->pending_session);
            if (err != ESP_OK) {
                return err;
            }
        }
        screen->pending_session = NULL;
    }
    return ESP_OK;
}

/* Sleep in slices that stay responsive to cancellation; raises once the job is asked to stop. */
static void lua_display_sleep(lua_State *L, uint32_t ms)
{
    while (true) {
        if (claw_lua_runtime_stop_requested(L)) {
            claw_lua_runtime_check_interrupt(L);
        }
        if (ms == 0) {
            return;
        }
        uint32_t step = ms < SCREEN_WAIT_SLICE_MS ? ms : SCREEN_WAIT_SLICE_MS;
        TickType_t ticks = pdMS_TO_TICKS(step);
        vTaskDelay(ticks > 0 ? ticks : 1);
        ms -= step;
    }
}

/* While a system overlay suspends RAW drawing, wait for it to close instead of failing the frame. */
static void screen_wait_resume(lua_State *L, lua_display_screen_t *screen)
{
    display_service_session_handle_t session = display_get_config(screen->handle)->session;
    while (!display_service_session_raw_ready(session)) {
        if (!display_service_session_is_valid(session)) {
            luaL_error(L, "display session was closed by the display service");
        }
        lua_display_sleep(L, SCREEN_RESUME_POLL_MS);
    }
    screen->suspended = false;
}

/*
 * Decide whether a RAW call that failed with ESP_ERR_INVALID_STATE should wait and retry. A suspension that
 * ended right after the failure gets one immediate retry; a repeated failure while drawing is allowed is real.
 */
static bool screen_should_retry(lua_display_screen_t *screen, esp_err_t err, int *ready_failures)
{
    if (err != ESP_ERR_INVALID_STATE) {
        return false;
    }
    if (display_service_session_raw_ready(display_get_config(screen->handle)->session)) {
        return ++*ready_failures <= 1;
    }
    screen->suspended = true;
    return true;
}

static void table_integer(lua_State *L, const char *field, lua_Integer value)
{
    lua_pushinteger(L, value);
    lua_setfield(L, -2, field);
}

static int lua_display_info(lua_State *L)
{
    display_handle_t handle = lua_display_check_screen(L)->handle;
    const display_config_t *config = display_get_config(handle);
    lua_createtable(L, 0, 6);
    table_integer(L, "width", config->info.width);
    table_integer(L, "height", config->info.height);
    lua_pushstring(L, config->pixel_format == DISPLAY_PIXEL_FORMAT_RGB565 ? "rgb565" : "rgb888");
    lua_setfield(L, -2, "format");
    table_integer(L, "buffers", config->framebuffer_count);
    table_integer(L, "framebufferBytes", (lua_Integer)display_get_stats(handle)->framebuffer_bytes);
    lua_pushboolean(L, config->info.touch_available);
    lua_setfield(L, -2, "touch");
    return 1;
}

static int lua_display_stats(lua_State *L)
{
    display_stats_t stats = *display_get_stats(lua_display_check_screen(L)->handle);
    lua_createtable(L, 0, 8);
    table_integer(L, "drawUs", stats.draw_us);
    table_integer(L, "presentUs", stats.present_us);
    table_integer(L, "syncUs", stats.sync_us);
    table_integer(L, "diffUs", stats.diff_us);
    table_integer(L, "dirtyPixels", (lua_Integer)stats.dirty_pixels);
    table_integer(L, "dirtyRects", (lua_Integer)stats.dirty_rects);
    table_integer(L, "submittedBytes", (lua_Integer)stats.submitted_bytes);
    table_integer(L, "framebufferBytes", (lua_Integer)stats.framebuffer_bytes);
    lua_display_profile_push(L, stats.draw_us);
    return 1;
}

static int lua_display_begin_frame(lua_State *L)
{
    lua_display_screen_t *screen = lua_display_check_screen(L);
    static const char *const fields[] = {"clear", "discard", NULL};
    bool clear = false, discard = false;
    canvas2d_color_t color = {.a = 255};
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_display_check_fields(L, 2, "beginFrame", fields);
        lua_display_raw_field(L, 2, "clear");
        if (!lua_isnil(L, -1)) {
            clear = true;
            color = lua_display_check_color(L, -1, "clear");
        }
        lua_pop(L, 1);
        discard = lua_display_field_bool(L, 2, "discard", false);
    }
    if (display_frame_active(screen->handle)) {
        return luaL_error(L, "display frame is already active");
    }
    esp_err_t err;
    int ready_failures = 0;
    do {
        if (screen->suspended) {
            screen_wait_resume(L, screen);
        }
        err = display_begin(screen->handle, clear, color, discard);
    } while (screen_should_retry(screen, err, &ready_failures));
    if (err != ESP_OK) {
        return lua_display_error(L, "beginFrame", err);
    }
    lua_display_context_frame_reset(L, 1);
    lua_display_profile_frame_start(L);
    int64_t now = esp_timer_get_time();
    lua_Integer dt_ms = screen->last_begin_us > 0 ? (lua_Integer)((now - screen->last_begin_us) / US_PER_MS) : 0;
    screen->last_begin_us = now;
    lua_pushinteger(L, dt_ms);
    lua_pushboolean(L, display_frame_lost(screen->handle));
    return 2;
}

static int lua_display_end_frame(lua_State *L)
{
    lua_display_screen_t *screen = lua_display_check_screen(L);
    static const char *const fields[] = {"full", NULL};
    bool full = false, updated = false;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_display_check_fields(L, 2, "endFrame", fields);
        full = lua_display_field_bool(L, 2, "full", false);
    }
    if (!display_frame_active(screen->handle)) {
        return luaL_error(L, "display frame is not active");
    }
    esp_err_t err;
    int ready_failures = 0;
    while (screen_should_retry(screen, err = display_present(screen->handle, full, &updated), &ready_failures)) {
        if (screen->suspended) {
            screen_wait_resume(L, screen);
        }
    }
    if (err != ESP_OK) {
        return lua_display_error(L, "endFrame", err);
    }
    lua_pushboolean(L, updated);
    return 1;
}

static void push_event(lua_State *L, const lua_display_event_t *event)
{
    lua_createtable(L, 0, 6);
    lua_pushstring(L, s_event_names[event->type]);
    lua_setfield(L, -2, "type");
    table_integer(L, "x", event->x);
    table_integer(L, "y", event->y);
    if (event->type == LUA_DISPLAY_EVENT_DOWN || event->type == LUA_DISPLAY_EVENT_MOVE || event->type == LUA_DISPLAY_EVENT_UP) {
        table_integer(L, "id", event->id);
    } else if (event->type == LUA_DISPLAY_EVENT_SWIPE) {
        table_integer(L, "dx", event->dx);
        table_integer(L, "dy", event->dy);
        bool horizontal = abs(event->dx) > abs(event->dy);
        lua_pushstring(L, horizontal ? (event->dx > 0 ? "right" : "left") : (event->dy > 0 ? "down" : "up"));
        lua_setfield(L, -2, "direction");
    }
}

static int lua_display_poll(lua_State *L)
{
    lua_display_screen_t *screen = lua_display_check_screen(L);
    lua_Integer timeout = luaL_optinteger(L, 2, 0);
    luaL_argcheck(L, timeout >= 0, 2, "timeout_ms must not be negative");
    if (timeout > INT32_MAX) {
        timeout = INT32_MAX;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout * US_PER_MS;
    lua_display_event_t event;
    while (!lua_display_input_pop(screen->input, &event)) {
        int64_t left_us = deadline - esp_timer_get_time();
        if (left_us <= 0) {
            lua_pushnil(L);
            return 1;
        }
        uint32_t left_ms = (uint32_t)((left_us + US_PER_MS - 1) / US_PER_MS);
        lua_display_sleep(L, left_ms < SCREEN_WAIT_SLICE_MS ? left_ms : SCREEN_WAIT_SLICE_MS);
    }
    push_event(L, &event);
    return 1;
}

static int lua_display_events_next(lua_State *L)
{
    lua_display_screen_t *screen = luaL_checkudata(L, lua_upvalueindex(1), LUA_DISPLAY_SCREEN_MT);
    lua_display_event_t event;
    if (screen->input == NULL || !lua_display_input_pop(screen->input, &event)) {
        return 0;
    }
    push_event(L, &event);
    return 1;
}

static int lua_display_events(lua_State *L)
{
    (void)lua_display_check_screen(L);
    lua_settop(L, 1);
    lua_pushcclosure(L, lua_display_events_next, 1);
    return 1;
}

static void lua_display_free_screenshot(void *ctx, const uint8_t *data)
{
    (void)ctx;
    heap_caps_free((void *)data);
}

/* The visible framebuffer is reused by later frames, so the screenshot owns a copy. */
static int lua_display_screenshot(lua_State *L)
{
    lua_display_screen_t *screen = lua_display_check_screen(L);
    const display_config_t *config = display_get_config(screen->handle);
    bool rgb565 = config->pixel_format == DISPLAY_PIXEL_FORMAT_RGB565;
    lua_image_frame_info_t info = {
        .width = config->info.width,
        .height = config->info.height,
        .timestamp_us = esp_timer_get_time(),
        .pixel_format = LUA_IMAGE_FOURCC_RGB565LE,
    };
    if (!rgb565) {
        strlcpy(info.pixel_format, LUA_IMAGE_FOURCC_BGR888, sizeof(info.pixel_format));
    }
    size_t bytes = (size_t)info.width * info.height * (rgb565 ? 2 : 3);
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    // Allocate before the snapshot: collecting garbage may run finalizers that present a new frame or close the screen.
    uint8_t *copy = claw_lua_alloc_native(L, bytes, LUA_IMAGE_FRAME_ALIGNMENT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (copy == NULL) {
        return claw_lua_module_error(L, "no_memory", "screenshot buffer allocation failed");
    }
    const uint8_t *pixels;
    if (screen->handle == NULL) {
        heap_caps_free(copy);
        return claw_lua_module_error(L, "invalid_state", "display screen is closed");
    }
    if (display_snapshot(screen->handle, &pixels) != ESP_OK) {
        heap_caps_free(copy);
        return claw_lua_module_error(L, "invalid_state", "screenshot requires a completed frame on its owning job");
    }
    memcpy(copy, pixels, bytes);
    esp_err_t err = lua_image_adopt_frame(frame, copy, bytes, &info, lua_display_free_screenshot, NULL);
    if (err != ESP_OK) {
        heap_caps_free(copy);
        return claw_lua_module_error(L, err == ESP_ERR_NO_MEM ? "no_memory" : "capture_failed", esp_err_to_name(err));
    }
    return 1;
}

static int lua_display_get_context(lua_State *L)
{
    return lua_display_context_get(L, true, lua_display_check_screen(L));
}

/* Methods first, then the read-only width and height properties; the method table is upvalue 1. */
static int lua_display_screen_index(lua_State *L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    const char *key = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "?";
    bool width = strcmp(key, "width") == 0;
    if (width || strcmp(key, "height") == 0) {
        const display_service_info_t *info = &display_get_config(lua_display_check_screen(L)->handle)->info;
        lua_pushinteger(L, width ? info->width : info->height);
        return 1;
    }
    const char *names[SCREEN_NAME_LIST_MAX + 1] = {"width", "height"};
    size_t count = 2;
    lua_pushnil(L);
    while (count < SCREEN_NAME_LIST_MAX && lua_next(L, lua_upvalueindex(1))) {
        lua_pop(L, 1);
        names[count++] = lua_tostring(L, -1);
    }
    names[count] = NULL;
    return lua_display_unknown_name(L, "canvas", "field", key, names, false);
}

static const luaL_Reg s_screen_methods[] = {
    {"getContext", lua_display_get_context}, {"info", lua_display_info}, {"stats", lua_display_stats},
    {"beginFrame", lua_display_begin_frame}, {"endFrame", lua_display_end_frame}, {"poll", lua_display_poll},
    {"events", lua_display_events}, {"screenshot", lua_display_screenshot}, {"profile", lua_display_profile_method},
    {NULL, NULL},
};

void lua_display_open_library(lua_State *L, const lua_display_frontend_t *frontend)
{
    if (luaL_newmetatable(L, LUA_DISPLAY_SCREEN_MT)) {
        luaL_setfuncs(L, frontend->screen_metamethods, 0);
        lua_newtable(L);
        luaL_setfuncs(L, s_screen_methods, 0);
        luaL_setfuncs(L, frontend->screen_methods, 0);
        lua_pushcclosure(L, lua_display_screen_index, 1);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    lua_display_paint_open(L);
    lua_display_context_open(L, frontend->draw_source);
    lua_newtable(L);
    lua_display_text_open(L);
    lua_display_path_open(L);
    lua_display_surface_register(L);
    lua_display_mesh_open(L);
    luaL_setfuncs(L, frontend->module_functions, 0);
    lua_display_profile_open(L);
}
