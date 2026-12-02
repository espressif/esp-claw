/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Only the display transport and object fixtures are replaced; renderer, Lua jobs,
// diagnostics, event queues, PNG writer and image reference generation are production code.
#include "lua_lvgl_private.h"
#include "claw_lua_value.h"
#include "display_core.h"
#include <assert.h>
#include <pthread.h>
#include <unistd.h>

lua_lvgl_state_t s_lvgl;
static pthread_mutex_t s_ui_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool s_ready, s_done, s_marked;
static lua_lvgl_obj_record_t s_button;
static lv_obj_t *s_label;
static const char *s_data;

esp_err_t lua_lvgl_lock(void)
{
    return pthread_mutex_lock(&s_ui_lock) ? ESP_FAIL : ESP_OK;
}

void lua_lvgl_unlock(void)
{
    pthread_mutex_unlock(&s_ui_lock);
}

bool display_service_session_is_active(display_service_session_handle_t session)
{
    return session != NULL;
}

bool display_service_session_is_valid(display_service_session_handle_t session)
{
    return session != NULL;
}

esp_err_t display_service_close(display_service_session_handle_t session)
{
    (void)session;
    return ESP_OK;
}

esp_err_t display_service_session_raw_blit(display_service_session_handle_t session, const display_service_raw_blit_t *blit)
{
    (void)session;
    (void)blit;
    return ESP_OK;
}

int lua_lvgl_error_esp(lua_State *L, const char *operation, esp_err_t err)
{
    return luaL_error(L, "%s: %d", operation, err);
}

bool lua_lvgl_opt_table(lua_State *L, int index)
{
    return lua_istable(L, index);
}

int lua_lvgl_get_opt_int_field(lua_State *L, int index, const char *field, int fallback)
{
    lua_getfield(L, index, field); int value = lua_isnil(L, -1) ? fallback : (int)luaL_checkinteger(L, -1); lua_pop(L, 1); return value;
}

lua_lvgl_obj_ud_t *lua_lvgl_check_ud(lua_State *L, int index)
{
    return luaL_checkudata(L, index, "fixture.obj");
}

lv_obj_t *lua_lvgl_validate_ud_locked(const lua_lvgl_obj_ud_t *ud, lua_lvgl_obj_type_t *type, const char **error)
{
    if (!ud->record->valid) {
        *error = "deleted";
        return NULL;
    }
    if (type) {
        *type = ud->record->type;
    }
    return ud->record->obj;
}

const char *lua_lvgl_metatable_for_type(lua_lvgl_obj_type_t type)
{
    (void)type;
    return "lvgl.obj.button";
}

static int fixture_create(lua_State *L)
{
    assert(lua_lvgl_lock() == ESP_OK);
    s_lvgl.runtime = claw_lua_runtime_from_state(L); s_lvgl.runtime_owner = L;
    strcpy(s_lvgl.job_id, claw_lua_runtime_job_id(L));
    s_lvgl.width = 96; s_lvgl.height = 64; s_lvgl.generation = 1;
    s_lvgl.runtime_initialized = true; s_lvgl.display_session = (void *)1;
    lv_obj_t *screen = lv_display_get_screen_active(s_lvgl.display);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x103060), 0);
    s_button.obj = lv_button_create(screen); lv_obj_set_size(s_button.obj, 60, 30); lv_obj_center(s_button.obj);
    s_button.valid = true; s_button.type = LUA_LVGL_OBJ_BUTTON; s_button.generation = 1; s_button.diagnostic_id = 1;
    s_label = lv_label_create(s_button.obj); lv_label_set_text(s_label, "Before"); lv_obj_center(s_label);
    s_lvgl.records = &s_button;
    lua_lvgl_unlock();
    lua_lvgl_obj_ud_t *ud = lua_newuserdata(L, sizeof(*ud)); ud->record = &s_button;
    if (luaL_newmetatable(L, "fixture.obj")) {
        lua_newtable(L); lua_pushcfunction(L, lua_lvgl_obj_on); lua_setfield(L, -2, "on"); lua_setfield(L, -2, "__index");
    }
    lua_setmetatable(L, -2);
    return 1;
}

static int fixture_ready(lua_State *L)
{
    (void)L;
    atomic_store(&s_ready, true);
    return 0;
}

static int fixture_done(lua_State *L)
{
    lua_pushboolean(L, atomic_load(&s_done));
    return 1;
}

static int fixture_mark(lua_State *L)
{
    assert(L == s_lvgl.runtime_owner); // Test callbacks never execute in the inspector VM.
    assert(lua_lvgl_lock() == ESP_OK); lv_label_set_text(s_label, "Clicked"); lua_lvgl_unlock();
    atomic_store(&s_marked, true); return 0;
}

static int fixture_finish(lua_State *L)
{
    (void)L;
    atomic_store(&s_done, true);
    return 0;
}

static int fixture_delay(lua_State *L)
{
    (void)L;
    usleep(1000);
    return 0;
}

static int fixture_delete(lua_State *L)
{
    (void)L; assert(lua_lvgl_lock() == ESP_OK);
    lua_lvgl_record_release_events_locked(&s_button);
    lv_obj_delete(s_button.obj); s_button.valid = false;
    lua_lvgl_unlock(); return 0;
}

static void fixture_cleanup(lua_State *L)
{
    if (L != s_lvgl.runtime_owner) {
        return;
    }
    assert(lua_lvgl_lock() == ESP_OK);
    lua_lvgl_record_release_events_locked(&s_button);
    lua_lvgl_drain_pending_unrefs_locked(L);
    s_lvgl.runtime_initialized = false; s_lvgl.runtime_owner = NULL; s_lvgl.runtime = NULL;
    lua_lvgl_unlock();
}

static int fixture_logs(lua_State *L)
{
    char *logs = NULL;
    esp_err_t err = claw_lua_runtime_tail(claw_lua_runtime_from_state(L), luaL_checkstring(L, 1), claw_lua_runtime_context(L), 0, 4096, &logs);
    assert(err == ESP_OK);
    lua_pushstring(L, logs);
    claw_lua_runtime_buffer_free(logs);
    return 1;
}

static int fixture_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"create", fixture_create}, {"ready", fixture_ready}, {"done", fixture_done},
        {"mark", fixture_mark}, {"finish", fixture_finish}, {"delay", fixture_delay}, {"delete", fixture_delete},
        {"logs", fixture_logs}, {NULL, NULL}
    };
    luaL_newlib(L, functions); lua_pushstring(L, s_data); lua_setfield(L, -2, "data_root"); return 1;
}

static int diagnostics_open(lua_State *L)
{
    lua_newtable(L);
    luaL_setfuncs(L, lua_lvgl_diagnostic_funcs, 0);
    return 1;
}

static int events_open(lua_State *L)
{
    lua_newtable(L);
    luaL_setfuncs(L, lua_lvgl_event_module_funcs, 0);
    return 1;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(display);
}

static void raw_capture_tests(void)
{
    for (int format = DISPLAY_PIXEL_FORMAT_RGB565; format <= DISPLAY_PIXEL_FORMAT_RGB888; ++format) {
        for (unsigned buffers = 1; buffers <= 2; ++buffers) {
            display_config_t config = {.session = (void *)1, .info = {.width = 2, .height = 2, .bits_per_pixel = format == DISPLAY_PIXEL_FORMAT_RGB565 ? 16 : 24},
                                       .pixel_format = format, .framebuffer_count = buffers
                                      };
            display_handle_t screen; assert(display_create(&config, &screen) == ESP_OK);
            const uint8_t *pixels; assert(display_snapshot(screen, &pixels) == ESP_ERR_INVALID_STATE);
            assert(display_begin(screen, true, (display_color_t) {
                .r = 255, .a = 255
            }) == ESP_OK);
            assert(display_snapshot(screen, &pixels) == ESP_ERR_INVALID_STATE);
            bool updated; assert(display_present(screen, false, &updated) == ESP_OK && updated);
            assert(display_snapshot(screen, &pixels) == ESP_OK);
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                assert(pixels[0] == 0 && pixels[1] == 248);
            } else {
                assert(pixels[0] == 0 && pixels[1] == 0 && pixels[2] == 255);
            }
            assert(display_begin(screen, true, (display_color_t) {
                .g = 255, .a = 255
            }) == ESP_OK);
            assert(display_present(screen, false, &updated) == ESP_OK && updated);
            assert(display_snapshot(screen, &pixels) == ESP_OK);
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                assert(pixels[0] == 224 && pixels[1] == 7);
            } else {
                assert(pixels[0] == 0 && pixels[1] == 255 && pixels[2] == 0);
            }
            assert(display_delete(screen) == ESP_OK);
        }
    }
}

static char *run(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context, const char *code, const char *path)
{
    claw_lua_request_t request = {.code = code, .path = path}; claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, context, id) == ESP_OK);
    claw_lua_job_snapshot_t snapshot;
    assert(claw_lua_runtime_wait(runtime, id, context, 10000, &snapshot) == ESP_OK);
    if (snapshot.status != CLAW_LUA_JOB_DONE) {
        fprintf(stderr, "%s\n", snapshot.json);
    }
    assert(snapshot.status == CLAW_LUA_JOB_DONE);
    char *json = snapshot.json; snapshot.json = NULL; claw_lua_runtime_snapshot_free(&snapshot); return json;
}

int main(int argc, char **argv)
{
    assert(argc == 3); s_data = argv[1];
    raw_capture_tests();
    lv_init(); s_lvgl.display = lv_display_create(96, 64);
    void *draw = calloc(96 * 64, 2); assert(draw);
    lv_display_set_buffers(s_lvgl.display, draw, NULL, 96 * 64 * 2, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(s_lvgl.display, flush);
    char *results; assert(asprintf(&results, "%s/results", s_data) > 0);
    claw_lua_runtime_config_t config = {.max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536,
                                        .max_vm_bytes = 1024 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 65536, .log_bytes = 4096, .result_storage_bytes = 65536,
                                        .result_ttl_seconds = 600, .default_timeout_ms = 8000, .max_nested_depth = 4, .task_stack_bytes = 16384,
                                        .data_root = s_data, .system_root = s_data, .results_dir = results
                                       };
    claw_lua_runtime_handle_t runtime; assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "fixture", fixture_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "lvgl", diagnostics_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "events", events_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_cleanup(runtime, fixture_cleanup) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "ui-test", .session_id = 1};
    const claw_lua_request_t owner = {.code = "local f=require('fixture'); local b=f.create(); b:on('clicked',function(e) assert(e.synthetic); f.mark() end); b:on('released',function() error('expected callback failure') end); f.ready(); while not f.done() do require('events').process_events(20) end; return true"};
    claw_lua_job_id_t owner_id; assert(claw_lua_runtime_submit(runtime, &owner, &context, owner_id) == ESP_OK);
    for (unsigned i = 0; i < 10000 && !atomic_load(&s_ready); ++i) {
        usleep(1000);
    }
    assert(atomic_load(&s_ready));
    claw_execution_context_t other = context; other.session_id = 2;
    char *json = run(runtime, &other, "local r,e=require('lvgl').inspect(); assert(r==nil and e.code=='forbidden'); return true", NULL); free(json);
    // Script path must be under a configured root.
    char *script; assert(asprintf(&script, "%s/feedback.lua", s_data) > 0);
    FILE *input = fopen(argv[2], "rb"), *output = fopen(script, "wb"); assert(input && output);
    int c; while ((c = fgetc(input)) != EOF) fputc(c, output); fclose(input); fclose(output);
    json = run(runtime, &context, NULL, script); free(json); free(script);
    assert(atomic_load(&s_marked));
    claw_lua_job_snapshot_t snapshot;
    assert(claw_lua_runtime_wait(runtime, owner_id, &context, 10000, &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_LUA_JOB_DONE); claw_lua_runtime_snapshot_free(&snapshot);
    json = run(runtime, &context, "local r,e=require('lvgl').inspect(); assert(r==nil and e.code=='not_available'); return true", NULL); free(json);
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK); assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    lv_display_delete(s_lvgl.display); lv_deinit(); free(draw); free(results);
    return 0;
}
