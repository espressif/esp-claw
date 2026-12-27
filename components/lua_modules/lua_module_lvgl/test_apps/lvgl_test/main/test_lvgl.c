/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_lua_runtime.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_image.h"
#include "lua_module_display.h"
#include "lua_module_lvgl.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_time.h"
#include "unity.h"

#define LVGL_PATH_BYTES      256
#define LVGL_DIR_MODE        0775
#define LVGL_JOB_TIMEOUT_MS  20000
#define LVGL_WAIT_SLACK_MS   1000
#define LVGL_STOP_TIMEOUT_MS 5000
#define LVGL_READY_POLLS     10000
#define LVGL_OWNER_SESSION   1
#define LVGL_OTHER_SESSION   2
#define LVGL_LOG_BYTES       4096

// Hand-off stages between the owner job and the inspecting job.
typedef enum {
    PROBE_IDLE = 0,
    PROBE_READY,
    PROBE_DELETE,
    PROBE_DELETED,
    PROBE_FINISH,
} probe_stage_t;

typedef struct {
    const char *name;
    const char *start;
    const char *end;
} lvgl_script_t;

extern const char ui_owner_start[] asm("_binary_ui_owner_lua_start");
extern const char ui_owner_end[] asm("_binary_ui_owner_lua_end");
extern const char ui_feedback_start[] asm("_binary_ui_feedback_lua_start");
extern const char ui_feedback_end[] asm("_binary_ui_feedback_lua_end");
extern const char lvgl_events_start[] asm("_binary_lvgl_events_lua_start");
extern const char lvgl_events_end[] asm("_binary_lvgl_events_lua_end");
extern const char lvgl_widgets_start[] asm("_binary_lvgl_widgets_test_lua_start");
extern const char lvgl_widgets_end[] asm("_binary_lvgl_widgets_test_lua_end");
extern const char lvgl_image_line_start[] asm("_binary_lvgl_image_line_lua_start");
extern const char lvgl_image_line_end[] asm("_binary_lvgl_image_line_lua_end");
extern const char lvgl_pixels_start[] asm("_binary_lvgl_pixels_lua_start");
extern const char lvgl_pixels_end[] asm("_binary_lvgl_pixels_lua_end");
extern const char lvgl_basic_start[] asm("_binary_lvgl_basic_lua_start");
extern const char lvgl_basic_end[] asm("_binary_lvgl_basic_lua_end");
extern const char lvgl_demos_start[] asm("_binary_lvgl_demos_lua_start");
extern const char lvgl_demos_end[] asm("_binary_lvgl_demos_lua_end");
extern const char lvgl_feedback_start[] asm("_binary_lvgl_feedback_lua_start");
extern const char lvgl_feedback_end[] asm("_binary_lvgl_feedback_lua_end");
extern const char lvgl_touch_start[] asm("_binary_lvgl_touch_lua_start");
extern const char lvgl_touch_end[] asm("_binary_lvgl_touch_lua_end");
extern const char lvgl_canvas_chart_start[] asm("_binary_lvgl_canvas_chart_lua_start");
extern const char lvgl_canvas_chart_end[] asm("_binary_lvgl_canvas_chart_lua_end");

static const lvgl_script_t s_scripts[] = {
    {"ui_owner.lua", ui_owner_start, ui_owner_end},
    {"ui_feedback.lua", ui_feedback_start, ui_feedback_end},
    {"lvgl_events.lua", lvgl_events_start, lvgl_events_end},
    {"lvgl_widgets_test.lua", lvgl_widgets_start, lvgl_widgets_end},
    {"lvgl_image_line.lua", lvgl_image_line_start, lvgl_image_line_end},
    {"lvgl_pixels.lua", lvgl_pixels_start, lvgl_pixels_end},
    {"lvgl_basic.lua", lvgl_basic_start, lvgl_basic_end},
    {"lvgl_demos.lua", lvgl_demos_start, lvgl_demos_end},
    {"lvgl_feedback.lua", lvgl_feedback_start, lvgl_feedback_end},
    {"lvgl_touch.lua", lvgl_touch_start, lvgl_touch_end},
    {"lvgl_canvas_chart.lua", lvgl_canvas_chart_start, lvgl_canvas_chart_end},
};

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_MODEL, .principal = "ui-test", .session_id = LVGL_OWNER_SESSION};
static claw_lua_runtime_handle_t s_runtime;
static char s_dir[LVGL_PATH_BYTES];
static char s_results[LVGL_PATH_BYTES];
static atomic_int s_stage;

static int probe_get(lua_State *L)
{
    lua_pushinteger(L, atomic_load(&s_stage));
    return 1;
}

static int probe_set(lua_State *L)
{
    atomic_store(&s_stage, (int)luaL_checkinteger(L, 1));
    return 0;
}

static int probe_delay(lua_State *L)
{
    (void)L;
    vTaskDelay(1);
    return 0;
}

static int probe_logs(lua_State *L)
{
    char *logs = NULL;
    esp_err_t err = claw_lua_runtime_tail(claw_lua_runtime_from_state(L), CLAW_LUA_JOB_BY_ID, luaL_checkstring(L, 1),
                                          claw_lua_runtime_context(L), 0,
                                          LVGL_LOG_BYTES, &logs);
    if (err != ESP_OK) {
        return luaL_error(L, "cannot read job logs: %s", esp_err_to_name(err));
    }
    lua_pushstring(L, logs);
    claw_lua_runtime_buffer_free(logs);
    return 1;
}

static int probe_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"get", probe_get}, {"set", probe_set}, {"delay", probe_delay}, {"logs", probe_logs}, {NULL, NULL},
    };
    static const struct {
        const char *name;
        probe_stage_t stage;
    } stages[] = {{"READY", PROBE_READY}, {"DELETE", PROBE_DELETE}, {"DELETED", PROBE_DELETED}, {"FINISH", PROBE_FINISH}};

    luaL_newlib(L, functions);
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
        lua_pushinteger(L, stages[i].stage);
        lua_setfield(L, -2, stages[i].name);
    }
    lua_pushstring(L, claw_test_runner_root());
    lua_setfield(L, -2, "data_root");
    return 1;
}

static void script_path(char *out, const char *name)
{
    TEST_ASSERT(snprintf(out, LVGL_PATH_BYTES, "%s/%s", s_dir, name) < LVGL_PATH_BYTES);
}

static void stage_script(const lvgl_script_t *script)
{
    char path[LVGL_PATH_BYTES];
    script_path(path, script->name);
    // EMBED_TXTFILES appends a NUL that must not reach the Lua loader.
    size_t length = (size_t)(script->end - script->start);
    length -= length && !script->start[length - 1];
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    size_t written = fwrite(script->start, 1, length, file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(length, written);
}

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    TEST_ASSERT(snprintf(s_dir, sizeof(s_dir), "%s/lvgl_test", root) < (int)sizeof(s_dir));
    TEST_ASSERT(snprintf(s_results, sizeof(s_results), "%s/lua_results", root) < (int)sizeof(s_results));
    TEST_ASSERT(mkdir(s_dir, LVGL_DIR_MODE) == 0 || errno == EEXIST);
    // storage resolves its root through claw_paths; keep it aligned with the runtime data root.
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    for (size_t i = 0; i < sizeof(s_scripts) / sizeof(s_scripts[0]); ++i) {
        stage_script(&s_scripts[i]);
    }
    atomic_store(&s_stage, PROBE_IDLE);
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 4096,
        .max_vm_bytes = 1024 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 65536,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = LVGL_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = root, .results_dir = s_results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_lvgl_register(s_runtime, root));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_display_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_time_register(s_runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_runtime_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_storage_register(s_runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_runtime, "probe", probe_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
}

void claw_test_case_teardown(void)
{
    // Clear the handle first so a failing delete cannot leak into the next case.
    claw_lua_runtime_handle_t runtime = s_runtime;
    s_runtime = NULL;
    if (runtime) {
        claw_lua_runtime_stop(runtime, LVGL_STOP_TIMEOUT_MS);
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    }
}

static void submit(const claw_lua_request_t *request, const claw_execution_context_t *context, claw_lua_job_id_t id)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, request, context, id));
}

static claw_lua_job_status_t wait_job(const char *label, const claw_lua_job_id_t id, const claw_execution_context_t *context)
{
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, CLAW_LUA_JOB_BY_ID, id, context, LVGL_JOB_TIMEOUT_MS + LVGL_WAIT_SLACK_MS, &snapshot));
    claw_lua_job_status_t status = snapshot.status;
    if (status != CLAW_LUA_JOB_DONE) {
        printf("%s: %s\n", label, snapshot.json);
    }
    claw_lua_runtime_snapshot_free(&snapshot);
    return status;
}

static claw_lua_job_status_t run_code(const char *code, const claw_execution_context_t *context)
{
    const claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    submit(&request, context, id);
    return wait_job(code, id, context);
}

static claw_lua_job_status_t run_script(const char *name, const char *args_json)
{
    char path[LVGL_PATH_BYTES];
    script_path(path, name);
    const claw_lua_request_t request = {.path = path, .args_json = args_json};
    claw_lua_job_id_t id;
    submit(&request, &s_context, id);
    return wait_job(name, id, &s_context);
}

TEST_CASE("lvgl feedback: a second job inspects and drives the owner UI", "[lvgl]")
{
    char path[LVGL_PATH_BYTES];
    script_path(path, "ui_owner.lua");
    const claw_lua_request_t owner = {.path = path};
    claw_lua_job_id_t owner_id;
    submit(&owner, &s_context, owner_id);
    for (unsigned i = 0; i < LVGL_READY_POLLS && atomic_load(&s_stage) != PROBE_READY; ++i) {
        vTaskDelay(1);
    }
    claw_execution_context_t other = s_context;
    other.session_id = LVGL_OTHER_SESSION;
    bool ready = atomic_load(&s_stage) == PROBE_READY;
    claw_lua_job_status_t foreign = ready ? run_code("local r,e=require('lvgl').inspect(); assert(r==nil and e.code=='forbidden'); return true", &other) : CLAW_LUA_JOB_FAILED;
    claw_lua_job_status_t feedback = ready ? run_script("ui_feedback.lua", NULL) : CLAW_LUA_JOB_FAILED;
    // Release the owner even when an earlier step failed, so it ends before teardown.
    atomic_store(&s_stage, PROBE_FINISH);
    claw_lua_job_status_t owner_status = wait_job("ui_owner.lua", owner_id, &s_context);
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, foreign);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, feedback);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, owner_status);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_code("local r,e=require('lvgl').inspect(); assert(r==nil and e.code=='not_available'); return true", &s_context));
}

TEST_CASE("lvgl events: callbacks register, cancel and drain", "[lvgl]")
{
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("lvgl_events.lua", NULL));
}

TEST_CASE("lvgl widgets: every widget type builds and updates", "[lvgl]")
{
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("lvgl_widgets_test.lua", "{\"hold_rounds\":0}"));
}

TEST_CASE("lvgl image and line: sources survive replacement while rendering", "[lvgl]")
{
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("lvgl_image_line.lua", NULL));
}

TEST_CASE("lvgl set_pixels: offscreen canvases and frames update an image in place", "[lvgl]")
{
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("lvgl_pixels.lua", NULL));
}

TEST_CASE("lvgl examples build, drive and capture a UI", "[lvgl][example]")
{
    static const char *const examples[] = {"lvgl_basic.lua", "lvgl_demos.lua", "lvgl_feedback.lua", "lvgl_touch.lua",
                                           "lvgl_canvas_chart.lua"
                                          };
    for (size_t i = 0; i < sizeof(examples) / sizeof(examples[0]); i++) {
        TEST_ASSERT_EQUAL_MESSAGE(CLAW_LUA_JOB_DONE, run_script(examples[i], NULL), examples[i]);
    }
}
