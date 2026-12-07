/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_ipc.h"
#include "lua_module_display.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_module.h"
#include "display_core.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "lua_display_context.h"
#include "lua_display_paint.h"
#include "lua_display_screen.h"
#include "lua_image.h"

static const char *TAG = "lua_display";
#define DISPLAY_MODULE_NAME "display"
#define DISPLAY_OWNER "lua_display"
#define DISPLAY_STATUS_LOCK_MS 1000

/* One instance per runtime; guard protects every field the exit gesture callback or another job can see. */
typedef struct {
    SemaphoreHandle_t guard;
    claw_lua_runtime_handle_t runtime;
    bool opened, recovering;
    lua_display_screen_t orphan;           /* Screen whose owner exited before it could be closed */
    char job_id[CLAW_LUA_JOB_ID_SIZE];     /* Job that owns the open screen */
} lua_display_module_t;

static char s_registry_screen_key;

static lua_display_module_t *display_module(lua_State *L)
{
    lua_display_module_t *module = claw_lua_module_context(L, DISPLAY_MODULE_NAME);
    if (module == NULL) {
        luaL_error(L, "display module is not registered with this runtime");
    }
    return module;
}

static void lua_display_exit_request(display_service_session_handle_t session, void *user_ctx)
{
    (void)session;
    lua_display_module_t *module = user_ctx;
    if (xSemaphoreTake(module->guard, 0) != pdTRUE) {
        return;
    }
    bool cancel = module->job_id[0] != '\0';
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_SERVICE, .principal = "display-gesture"};
    esp_err_t err = cancel ? claw_lua_runtime_cancel(module->runtime, module->job_id, &context) : ESP_OK;
    xSemaphoreGive(module->guard);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "exit gesture cancellation failed: %s", esp_err_to_name(err));
    }
}

/* Pin the screen at an absolute stack index until close or job exit, or unpin it when index is 0. */
static void pin_screen(lua_State *L, int index)
{
    /* The registry slot is preallocated at module load, so these updates cannot allocate. */
    if (index != 0) {
        lua_pushvalue(L, index);
    } else {
        lua_pushboolean(L, false);
    }
    lua_rawsetp(L, LUA_REGISTRYINDEX, &s_registry_screen_key);
}

static void release_ownership(lua_display_module_t *module)
{
    if (xSemaphoreTake(module->guard, portMAX_DELAY) == pdTRUE) {
        module->opened = false;
        module->job_id[0] = '\0';
        xSemaphoreGive(module->guard);
    }
}

static esp_err_t lua_display_close_native(lua_State *L, lua_display_module_t *module, lua_display_screen_t *screen)
{
    if (screen->handle == NULL && screen->pending_session == NULL && screen->input == NULL) {
        return ESP_OK;
    }
    esp_err_t err = lua_display_screen_stop(screen);
    if (err != ESP_OK) {
        return err;
    }
    release_ownership(module);
    pin_screen(L, 0);
    return ESP_OK;
}

static void lua_display_orphan_native(lua_State *L, lua_display_module_t *module, lua_display_screen_t *screen)
{
    if (screen->handle == NULL && screen->pending_session == NULL) {
        return;
    }
    if (screen->handle != NULL) {
        esp_err_t err = display_detach_for_cleanup(screen->handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "screen cleanup detach failed: %s", esp_err_to_name(err));
            return;
        }
    }
    if (xSemaphoreTake(module->guard, portMAX_DELAY) != pdTRUE) {
        return;
    }
    bool transferred = module->orphan.handle == NULL && module->orphan.pending_session == NULL;
    if (transferred) {
        module->orphan = *screen;
        screen->handle = NULL;
        screen->pending_session = NULL;
    }
    xSemaphoreGive(module->guard);
    if (transferred) {
        pin_screen(L, 0);
    } else {
        ESP_LOGE(TAG, "screen cleanup orphan slot occupied");
    }
}

static void lua_display_close_or_orphan(lua_State *L, lua_display_screen_t *screen, const char *when)
{
    lua_display_module_t *module = claw_lua_module_context(L, DISPLAY_MODULE_NAME);
    if (module == NULL) {
        return;
    }
    esp_err_t err = lua_display_close_native(L, module, screen);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s display close failed: %s", when, esp_err_to_name(err));
        lua_display_orphan_native(L, module, screen);
    }
}

static int lua_display_close(lua_State *L)
{
    lua_display_screen_t *screen = luaL_checkudata(L, 1, LUA_DISPLAY_SCREEN_MT);
    esp_err_t err = lua_display_close_native(L, display_module(L), screen);
    return err == ESP_OK ? 0 : lua_display_error(L, "close", err);
}

static int lua_display_gc(lua_State *L)
{
    lua_display_screen_t *screen = luaL_testudata(L, 1, LUA_DISPLAY_SCREEN_MT);
    if (screen != NULL) {
        lua_display_close_or_orphan(L, screen, "finalizer");
    }
    return 0;
}

static void lua_display_exit_cleanup(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_registry_screen_key);
    lua_display_screen_t *screen = luaL_testudata(L, -1, LUA_DISPLAY_SCREEN_MT);
    if (screen != NULL) {
        lua_display_close_or_orphan(L, screen, "job exit");
    }
    lua_pop(L, 1);
}

/* Close a screen left behind by an exited job; the caller holds the guard and gets it back held. */
static esp_err_t recover_orphan_locked(lua_State *L, lua_display_module_t *module)
{
    lua_display_screen_t orphan = module->orphan;
    module->orphan = (lua_display_screen_t) {
        0
    };
    module->recovering = true;
    xSemaphoreGive(module->guard);
    esp_err_t err = lua_display_screen_stop(&orphan);
    if (xSemaphoreTake(module->guard, portMAX_DELAY) != pdTRUE) {
        luaL_error(L, "display guard unavailable");
    }
    if (err != ESP_OK) {
        module->orphan = orphan;
    } else {
        module->opened = false;
    }
    module->recovering = false;
    return err;
}

/* Claim the module for this job; ESP_ERR_INVALID_STATE means another owner holds the screen. */
static esp_err_t claim_screen(lua_State *L, lua_display_module_t *module)
{
    if (xSemaphoreTake(module->guard, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_OK;
    if (module->recovering) {
        err = ESP_ERR_INVALID_STATE;
    } else if (module->opened && (module->orphan.handle != NULL || module->orphan.pending_session != NULL)) {
        err = recover_orphan_locked(L, module);
    }
    if (err == ESP_OK && module->opened) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        const char *job_id = claw_lua_runtime_job_id(L);
        module->opened = true;
        strlcpy(module->job_id, job_id ? job_id : "", sizeof(module->job_id));
    }
    xSemaphoreGive(module->guard);
    return err;
}

static esp_err_t try_open(lua_State *L, lua_display_module_t *module, int screen_index)
{
    lua_display_screen_t *screen = lua_touserdata(L, screen_index);
    esp_err_t err = claim_screen(L, module);
    if (err != ESP_OK) {
        return err;
    }
    pin_screen(L, screen_index);
    display_service_session_handle_t session = NULL;
    err = display_service_open(&(display_service_session_config_t) {
        .owner_name = DISPLAY_OWNER, .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
        .exit_request_cb = lua_display_exit_request, .user_ctx = module,
    }, &session);
    if (err == ESP_OK) {
        err = lua_display_screen_start(screen, session);
    }
    if (err == ESP_OK) {
        return ESP_OK;
    }
    if (screen->pending_session != NULL || screen->handle != NULL) {
        /* Rollback could not close the session; the pinned screen keeps ownership until cleanup closes it. */
        ESP_LOGE(TAG, "open rollback incomplete: %s", esp_err_to_name(err));
        return err;
    }
    release_ownership(module);
    pin_screen(L, 0);
    return err;
}

static int open_failure(lua_State *L, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_STATE:
        return claw_lua_module_error(L, "busy", "the display is used by another owner");
    case ESP_ERR_NO_MEM:
        return claw_lua_module_error(L, "no_memory", "not enough memory for the display");
    case ESP_ERR_NOT_SUPPORTED:
        return claw_lua_module_error(L, "not_supported", "the display color depth is not supported");
    default:
        return lua_display_error(L, "open", err);
    }
}

static int lua_display_open(lua_State *L)
{
    lua_display_module_t *module = display_module(L);
    if (claw_lua_ipc_background(L)) {
        return luaL_error(L, "background Apps cannot open the display");
    }
    lua_display_check_open_args(L);
    lua_display_screen_t *screen = lua_newuserdatauv(L, sizeof(*screen), LUA_DISPLAY_SCREEN_USER_VALUES);
    *screen = (lua_display_screen_t) {
        0
    };
    luaL_setmetatable(L, LUA_DISPLAY_SCREEN_MT);
    esp_err_t err = try_open(L, module, lua_gettop(L));
    return err == ESP_OK ? 1 : open_failure(L, err);
}

static esp_err_t draw_frame(lua_State *L, int index, canvas2d_format_t format, const lua_display_image_draw_t *draw)
{
    bool rgb565 = format == CANVAS2D_FORMAT_RGB565;
    lua_image_view_t image = {0};
    esp_err_t err = lua_image_get_view(L, index, rgb565 ? LUA_IMAGE_FORMAT_RGB565LE : LUA_IMAGE_FORMAT_BGR888, &image);
    if (err == ESP_ERR_INVALID_ARG) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (err != ESP_OK) {
        return err;
    }
    // The view is borrowed, so raising here leaks nothing.
    canvas2d_handle_t canvas = lua_display_check_canvas(L);
    err = lua_display_draw_image(canvas, draw, &(canvas2d_image_t) {
        .pixels = image.data, .length = image.bytes, .width = image.width, .height = image.height,
        .format = rgb565 ? CANVAS2D_IMAGE_RGB565 : CANVAS2D_IMAGE_BGR888,
    });
    lua_image_release_view(&image);
    return err;
}

static const char *service_state(void)
{
    if (!display_service_is_started()) {
        return "not_started";
    }
    if (display_service_lock() != ESP_OK) {
        return "unknown";
    }
    const char *state = display_service_has_exclusive_session() ? "busy" : "available";
    display_service_unlock();
    return state;
}

static int lua_display_status(lua_State *L)
{
    lua_display_module_t *module = display_module(L);
    char job_id[CLAW_LUA_JOB_ID_SIZE] = {0};
    if (xSemaphoreTake(module->guard, pdMS_TO_TICKS(DISPLAY_STATUS_LOCK_MS)) != pdTRUE) {
        return claw_lua_module_error(L, "busy", "display state is unavailable");
    }
    bool opened = module->opened;
    memcpy(job_id, module->job_id, sizeof(job_id));
    xSemaphoreGive(module->guard);
    lua_createtable(L, 0, 2);
    lua_pushstring(L, opened ? "busy" : service_state());
    lua_setfield(L, -2, "state");
    if (opened && job_id[0]) {
        lua_pushstring(L, job_id);
        lua_setfield(L, -2, "job_id");
    }
    return 1;
}

static const luaL_Reg s_screen_metamethods[] = {
    {"__gc", lua_display_gc}, {"__close", lua_display_close},
    {NULL, NULL},
};

static const luaL_Reg s_screen_methods[] = {
    {"close", lua_display_close},
    {NULL, NULL},
};

static const luaL_Reg s_module_functions[] = {
    {"open", lua_display_open}, {"status", lua_display_status},
    {NULL, NULL},
};

static const lua_display_frontend_t s_frontend = {
    .screen_metamethods = s_screen_metamethods, .screen_methods = s_screen_methods,
    .module_functions = s_module_functions, .draw_source = draw_frame,
};

int luaopen_display(lua_State *L)
{
    pin_screen(L, 0);
    lua_display_open_library(L, &s_frontend);
    return 1;
}

static void lua_display_module_delete(void *ctx)
{
    lua_display_module_t *module = ctx;
    if (module != NULL) {
        vSemaphoreDelete(module->guard);
        free(module);
    }
}

esp_err_t lua_module_display_register(claw_lua_runtime_handle_t runtime)
{
    lua_display_module_t *module = calloc(1, sizeof(*module));
    if (module == NULL) {
        return ESP_ERR_NO_MEM;
    }
    module->runtime = runtime;
    module->guard = xSemaphoreCreateMutex();
    if (module->guard == NULL) {
        free(module);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, DISPLAY_MODULE_NAME, luaopen_display, module,
                                                     lua_display_module_delete);
    if (err != ESP_OK) {
        lua_display_module_delete(module);
        return err;
    }
    return claw_lua_runtime_register_cleanup(runtime, lua_display_exit_cleanup);
}

CLAW_LUA_MODULE_DEFINE(lua_module_display_desc, "display", lua_module_display_register);
