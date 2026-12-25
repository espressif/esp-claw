/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <string.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "display_core.h"
#include "display_service.h"
#include "display_test_raw.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_image.h"
#include "lua_module_display.h"
#include "lua_module_json.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_system.h"
#include "lua_module_time.h"
#include "unity.h"

#define DISPLAY_PATH_BYTES   256
#define DISPLAY_ARGS_BYTES   (2 * DISPLAY_PATH_BYTES)
#define DISPLAY_OPEN_POLLS   10000
#define DISPLAY_CAPTURE_SIZE 2
#define DISPLAY_RGB565_BITS  16
#define DISPLAY_RGB888_BITS  24
#define DISPLAY_ROW_WIDTH    4
#define DISPLAY_ROW_BYTES    (DISPLAY_ROW_WIDTH * 2)
#define DISPLAY_IMAGE_FILE   "display_image.png"
// 8x8 RGB gradient PNG, small enough to pass through job args.
#define DISPLAY_IMAGE_PNG_HEX                                                                                          \
    "89504e470d0a1a0a0000000d49484452000000080000000808020000004b6d29dc0000006c4944415478da15cd41150051084251a3188528" \
    "467951884214a2cc1f975c0ece0c3b68b881c143860e33cb2e5a6e61f192a5fb40ac903881b088a81e1c7be8b883c3478ede837fe0555ff8" \
    "9f21d0f76ecc1a99f31fdbc4d40fc20685cb5f7648681e942d2ad77fc225a5e503c67b5801573936f20000000049454e44ae426082"

CLAW_TEST_LUA_EMBEDDED(display_contract_lua);
CLAW_TEST_LUA_EMBEDDED(display_busy_contract_lua);
CLAW_TEST_LUA_EMBEDDED(display_bdf_font_contract_lua);
CLAW_TEST_LUA_EMBEDDED(display_image_contract_lua);
CLAW_TEST_LUA_EMBEDDED(display_perf_contract_lua);
CLAW_TEST_LUA_EMBEDDED(bdf_to_dfn_lua);
CLAW_TEST_LUA_EMBEDDED(display_capture_lua);
CLAW_TEST_LUA_EMBEDDED(display_color_bars_lua);
CLAW_TEST_LUA_EMBEDDED(display_pixels_demo_lua);
CLAW_TEST_LUA_EMBEDDED(display_shapes_lua);
CLAW_TEST_LUA_EMBEDDED(display_text_style_demo_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("display_contract.lua", display_contract_lua),
    CLAW_TEST_LUA_SCRIPT("display_busy_contract.lua", display_busy_contract_lua),
    CLAW_TEST_LUA_SCRIPT("display_bdf_font_contract.lua", display_bdf_font_contract_lua),
    CLAW_TEST_LUA_SCRIPT("display_image_contract.lua", display_image_contract_lua),
    CLAW_TEST_LUA_SCRIPT("display_perf_contract.lua", display_perf_contract_lua),
    CLAW_TEST_LUA_SCRIPT("bdf_to_dfn.lua", bdf_to_dfn_lua),
    CLAW_TEST_LUA_SCRIPT("display_capture.lua", display_capture_lua),
    CLAW_TEST_LUA_SCRIPT("display_color_bars.lua", display_color_bars_lua),
    CLAW_TEST_LUA_SCRIPT("display_pixels_demo.lua", display_pixels_demo_lua),
    CLAW_TEST_LUA_SCRIPT("display_shapes.lua", display_shapes_lua),
    CLAW_TEST_LUA_SCRIPT("display_text_style_demo.lua", display_text_style_demo_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_display_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_image_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_json_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_storage_register(runtime, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_system_register(runtime, NULL);
    }
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
    };
    display_test_raw_reset();
    claw_test_lua_begin(&config);
}

static void input_test_cleanup(void);

void claw_test_case_teardown(void)
{
    input_test_cleanup();
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

static void submit(const char *name, const char *args_json, claw_lua_job_id_t id)
{
    char path[DISPLAY_PATH_BYTES];
    claw_test_lua_path(name, path, sizeof(path));
    const claw_lua_request_t request = {.path = path, .args_json = args_json};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(claw_test_lua_runtime(), &request, claw_test_lua_context(), id));
}

static display_service_session_handle_t open_raw_session(void)
{
    display_service_session_handle_t session = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "display_test", .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
    }, &session));
    return session;
}

TEST_CASE("display capture: presented frames become snapshots in either pixel format", "[display]")
{
    for (int format = DISPLAY_PIXEL_FORMAT_RGB565; format <= DISPLAY_PIXEL_FORMAT_RGB888; ++format) {
        for (uint8_t buffers = 1; buffers <= 2; ++buffers) {
            const display_config_t config = {
                .session = open_raw_session(),
                .info = {
                    .width = DISPLAY_CAPTURE_SIZE, .height = DISPLAY_CAPTURE_SIZE,
                    .bits_per_pixel = format == DISPLAY_PIXEL_FORMAT_RGB565 ? DISPLAY_RGB565_BITS : DISPLAY_RGB888_BITS
                },
                .pixel_format = format, .framebuffer_count = buffers,
            };
            display_handle_t screen;
            TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
            const uint8_t *pixels;
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, display_snapshot(screen, &pixels));
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, true, (canvas2d_color_t) {
                .r = 255, .a = 255
            }, false));
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, display_snapshot(screen, &pixels));
            bool updated = false;
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_TRUE(updated);
            TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0xf8
                }), pixels, 2);
            } else {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0x00, 0xff
                }), pixels, 3);
            }
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, true, (canvas2d_color_t) {
                .g = 255, .a = 255
            }, false));
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_TRUE(updated);
            TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0xe0, 0x07
                }), pixels, 2);
            } else {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0xff, 0x00
                }), pixels, 3);
            }
            TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));
            TEST_ASSERT_FALSE(display_service_has_exclusive_session());
        }
    }
}

static uint16_t rgb565_at(const uint8_t *pixels, int x)
{
    return (uint16_t)(pixels[x * 2] | (pixels[x * 2 + 1] << 8));
}

static void fill_pixel(display_handle_t screen, int x, uint16_t rgb565)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = (canvas2d_color_t) {
        .r = (uint8_t)((rgb565 >> 11) * 255 / 31), .g = (uint8_t)(((rgb565 >> 5) & 63) * 255 / 63),
        .b = (uint8_t)((rgb565 & 31) * 255 / 31), .a = 255
    };
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(display_canvas(screen), x, 0, 1, 1, &paint));
}

static display_config_t row_config(unsigned raw_frames)
{
    return (display_config_t) {
        .session = open_raw_session(),
        .info = {.width = DISPLAY_ROW_WIDTH, .height = 1, .bits_per_pixel = DISPLAY_RGB565_BITS, .raw_frame_count = raw_frames},
        .pixel_format = DISPLAY_PIXEL_FORMAT_RGB565, .framebuffer_count = 1,
    };
}

TEST_CASE("display RAW damage expands to the panel's aligned window", "[display]")
{
    display_config_t config = row_config(0);
    config.info.height = 2;
    config.info.raw_x_alignment = DISPLAY_ROW_WIDTH;
    config.info.raw_y_alignment = config.info.height;
    display_handle_t screen;
    TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
    bool updated = false;
    for (int x = 0; x < 2; ++x) {
        TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
            0
        }, false));
        fill_pixel(screen, x, 0xF800);
        TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
        TEST_ASSERT_TRUE(updated);
    }
    TEST_ASSERT_EQUAL(DISPLAY_ROW_WIDTH, display_test_raw_last_blit_width());
    TEST_ASSERT_EQUAL(DISPLAY_ROW_BYTES * config.info.height, display_get_stats(screen)->submitted_bytes);
    TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));
}

TEST_CASE("display panel frames: lent buffers keep the previous image in any rotation", "[display]")
{
    static const uint16_t colors[DISPLAY_ROW_WIDTH] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    for (unsigned count = 2; count <= DISPLAY_TEST_PANEL_MAX_FRAMES; ++count) {
        uint8_t frames[DISPLAY_TEST_PANEL_MAX_FRAMES][DISPLAY_ROW_BYTES];
        memset(frames, 0xAA, sizeof(frames));
        display_test_raw_lend_frames((uint8_t *const[]) {
            frames[0], frames[1], frames[2]
        }, count);
        const display_config_t config = row_config(count);
        display_handle_t screen;
        TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
        TEST_ASSERT_EQUAL(count, display_get_config(screen)->framebuffer_count);
        TEST_ASSERT_EQUAL(0, display_get_stats(screen)->framebuffer_bytes);
        bool updated = false;
        const uint8_t *pixels;
        for (int frame = 0; frame < DISPLAY_ROW_WIDTH; ++frame) {
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
                0
            }, false));
            fill_pixel(screen, frame, colors[frame]);
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_TRUE(updated);
            TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
            for (int x = 0; x < DISPLAY_ROW_WIDTH; ++x) {
                TEST_ASSERT_EQUAL_HEX16(x <= frame ? colors[x] : 0, rgb565_at(pixels, x));
            }
        }
        // Frames that draw nothing present nothing; the next drawn frame still builds on the last image.
        for (int frame = 0; frame < 2; ++frame) {
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
                0
            }, false));
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_FALSE(updated);
        }
        TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
            0
        }, false));
        fill_pixel(screen, 0, 0);
        TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
        TEST_ASSERT_TRUE(updated);
        TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
        for (int x = 0; x < DISPLAY_ROW_WIDTH; ++x) {
            TEST_ASSERT_EQUAL_HEX16(x ? colors[x] : 0, rgb565_at(pixels, x));
        }
        TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));
        display_test_raw_reset();
    }
}

TEST_CASE("display RAW failure: owned buffers resend the screen, lent buffers are not trusted", "[display]")
{
    const uint16_t red = 0xF800;
    display_config_t config = row_config(0);
    display_handle_t screen;
    TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
    bool updated = false;
    for (int frame = 0; frame < 2; ++frame) {
        TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
            0
        }, false));
        fill_pixel(screen, frame, red);
        TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
    }
    TEST_ASSERT_EQUAL(1, display_test_raw_last_blit_width());
    TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
        0
    }, false));
    fill_pixel(screen, 2, red);
    display_test_raw_fail_with(ESP_FAIL);
    TEST_ASSERT_EQUAL(ESP_FAIL, display_present(screen, false, &updated));
    display_test_raw_fail_with(ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
    TEST_ASSERT_EQUAL(DISPLAY_ROW_WIDTH, display_test_raw_last_blit_width());
    TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));

    uint8_t frames[2][DISPLAY_ROW_BYTES];
    display_test_raw_lend_frames((uint8_t *const[]) {
        frames[0], frames[1]
    }, 2);
    config = row_config(2);
    TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
    TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
        0
    }, false));
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = (canvas2d_color_t) {
        .r = 255, .a = 255
    };
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(display_canvas(screen), 0, 0, DISPLAY_ROW_WIDTH, 1, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
    display_test_raw_fail_with(ESP_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, display_begin(screen, false, (canvas2d_color_t) {
        0
    }, false));
    display_test_raw_fail_with(ESP_OK);
    // Others may have drawn while RAW mode was lost; the next frame must not build on either buffer.
    memset(frames, 0xAA, sizeof(frames));
    TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
        0
    }, false));
    TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, true, &updated));
    const uint8_t *pixels;
    TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
    TEST_ASSERT_EACH_EQUAL_HEX8(0, pixels, DISPLAY_ROW_BYTES);

    TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));
    display_test_raw_reset();
}

TEST_CASE("display contract: drawing, dirty tracking and repeated open/close", "[display]")
{
    claw_test_lua_expect_file("display_contract.lua", "{\"cycles\":20}", CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("display busy: one job owns the screen until it exits", "[display]")
{
    claw_lua_job_id_t holder;
    submit("display_busy_contract.lua", "{\"hold_ms\":1000}", holder);
    for (unsigned i = 0; i < DISPLAY_OPEN_POLLS && !display_service_has_exclusive_session(); ++i) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE(display_service_has_exclusive_session());
    claw_test_lua_expect_file("display_busy_contract.lua", "{\"expect_busy\":true}", CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_wait(holder, CLAW_LUA_JOB_DONE, NULL);
    // The owner releases the screen before its job reports completion, so the next open needs no retry.
    claw_test_lua_expect_file("display_busy_contract.lua", "{\"expect_free\":true}", CLAW_LUA_JOB_DONE, NULL);
    // A job that fails while holding the screen must release it on exit.
    claw_test_lua_expect_file("display_busy_contract.lua", "{\"exit_without_close\":true,\"raise_error\":true}", CLAW_LUA_JOB_FAILED, NULL);
    TEST_ASSERT_FALSE(display_service_has_exclusive_session());
}

TEST_CASE("display perf: repeated presents report steady dirty regions", "[display]")
{
    claw_test_lua_expect_file("display_perf_contract.lua", "{\"frames\":10}", CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("display image: drawImage forms draw, invalid input leaves the frame clean", "[display]")
{
    char path[DISPLAY_PATH_BYTES], args[DISPLAY_ARGS_BYTES];
    claw_test_lua_path(DISPLAY_IMAGE_FILE, path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"hex\":\"%s\"}", path, DISPLAY_IMAGE_PNG_HEX) <
                (int)sizeof(args));
    claw_test_lua_expect_code("local bytes = args.hex:gsub('%x%x', function(b) return string.char(tonumber(b, 16)) end)\n"
                              "local file <close> = assert(io.open(args.path, 'wb'))\n"
                              "assert(file:write(bytes) and file:close())\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"image_path\":\"%s\"}", path) < (int)sizeof(args));
    claw_test_lua_expect_file("display_image_contract.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("display BDF fonts convert to DFN and render with native metrics", "[display]")
{
    claw_test_lua_expect_file("display_bdf_font_contract.lua", "{\"action\":\"prepare\"}", CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_expect_file("bdf_to_dfn.lua", "{\"input\":\"display_font_contract.bdf\",\"output\":\"display_font_contract.dfn\"}",
                              CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_expect_file("display_bdf_font_contract.lua", "{\"action\":\"verify\"}", CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("display examples draw on the headless screen", "[display][example]")
{
    static const char *const demos[] = {"display_color_bars.lua", "display_pixels_demo.lua", "display_shapes.lua", "display_text_style_demo.lua"};
    for (size_t i = 0; i < sizeof(demos) / sizeof(demos[0]); i++) {
        claw_test_lua_expect_file(demos[i], NULL, CLAW_LUA_JOB_DONE, NULL);
    }
    claw_test_lua_expect_file("display_capture.lua", NULL, CLAW_LUA_JOB_DONE, "image/jpeg");
}

#define DISPLAY_INPUT_TEST_BTN_X       120
#define DISPLAY_INPUT_TEST_BTN_Y       80
#define DISPLAY_INPUT_TEST_BTN_SIZE    80
#define DISPLAY_INPUT_TEST_CENTER_X    160
#define DISPLAY_INPUT_TEST_CENTER_Y    120
#define DISPLAY_INPUT_TEST_BOTTOM_Y    236
#define DISPLAY_INPUT_TEST_EDGE_BTN_Y  220
#define DISPLAY_INPUT_TEST_EDGE_BTN_H  20

typedef struct {
    unsigned pressed_count;
    unsigned clicked_count;
    unsigned app_edge_clicked_count;
    unsigned exit_requests;
    unsigned observer_events;
    uint8_t last_observer_count;
} display_input_test_ctx_t;

typedef struct {
    display_input_test_ctx_t ctx;
    display_service_session_handle_t shared;
    display_service_session_handle_t exclusive;
    display_service_touch_observer_handle_t observer;
    lv_obj_t *home_screen;
    lv_obj_t *app_screen;
    bool locked;
} display_input_test_fixture_t;

static display_input_test_fixture_t s_input_fixture;

static void input_test_cleanup(void)
{
    if (!s_input_fixture.shared && !s_input_fixture.exclusive &&
            s_input_fixture.observer == DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID &&
            !s_input_fixture.home_screen && !s_input_fixture.app_screen &&
            !s_input_fixture.locked) {
        display_test_raw_reset();
        return;
    }

    if (s_input_fixture.shared && !s_input_fixture.locked && display_service_lock() == ESP_OK) {
        s_input_fixture.locked = true;
    }
    if (s_input_fixture.exclusive) {
        (void)display_service_close(s_input_fixture.exclusive);
        s_input_fixture.exclusive = NULL;
    }
    if (s_input_fixture.locked) {
        if (s_input_fixture.app_screen) {
            lv_obj_delete(s_input_fixture.app_screen);
            s_input_fixture.app_screen = NULL;
        }
        if (s_input_fixture.home_screen) {
            display_service_set_default_screen_locked(NULL);
            lv_obj_delete(s_input_fixture.home_screen);
            s_input_fixture.home_screen = NULL;
        }
        display_service_unlock();
        s_input_fixture.locked = false;
    }
    if (s_input_fixture.observer != DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID) {
        (void)display_service_remove_touch_observer(s_input_fixture.observer);
        s_input_fixture.observer = DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID;
    }
    if (s_input_fixture.shared) {
        (void)display_service_close(s_input_fixture.shared);
        s_input_fixture.shared = NULL;
    }
    memset(&s_input_fixture.ctx, 0, sizeof(s_input_fixture.ctx));
    display_test_raw_reset();
}

static void input_test_btn_event_cb(lv_event_t *event)
{
    display_input_test_ctx_t *ctx = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        ctx->pressed_count++;
    } else if (code == LV_EVENT_CLICKED) {
        ctx->clicked_count++;
    }
}

static void input_test_edge_btn_event_cb(lv_event_t *event)
{
    display_input_test_ctx_t *ctx = lv_event_get_user_data(event);
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        ctx->app_edge_clicked_count++;
    }
}

static void input_test_exit_cb(display_service_session_handle_t session, void *user_ctx)
{
    (void)session;
    display_input_test_ctx_t *ctx = user_ctx;
    ctx->exit_requests++;
}

static void input_test_touch_observer_cb(const display_service_touch_snapshot_t *snapshot, void *user_ctx)
{
    display_input_test_ctx_t *ctx = user_ctx;
    ctx->observer_events++;
    ctx->last_observer_count = snapshot->count;
}

static void input_test_step(lv_indev_t *indev, int32_t x, int32_t y, bool pressed)
{
    display_test_touch_set(x, y, pressed);
    lv_indev_read(indev);
}

TEST_CASE("display input: exclusive exit drains active touch until release", "[display]")
{
    memset(&s_input_fixture, 0, sizeof(s_input_fixture));
    s_input_fixture.observer = DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID;
    display_input_test_ctx_t *ctx = &s_input_fixture.ctx;

    display_test_touch_enable(true);
    display_test_touch_set(0, 0, false);

    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "input_test_home",
        .mode = DISPLAY_SERVICE_MODE_SHARED_LVGL,
    }, &s_input_fixture.shared));
    TEST_ASSERT_EQUAL(ESP_OK, display_service_add_touch_observer(input_test_touch_observer_cb, ctx,
                                                                 &s_input_fixture.observer));

    TEST_ASSERT_EQUAL(ESP_OK, display_service_lock());
    s_input_fixture.locked = true;
    s_input_fixture.home_screen = lv_obj_create(NULL);
    TEST_ASSERT_NOT_NULL(s_input_fixture.home_screen);
    lv_obj_t *btn = lv_button_create(s_input_fixture.home_screen);
    TEST_ASSERT_NOT_NULL(btn);
    lv_obj_set_size(btn, DISPLAY_INPUT_TEST_BTN_SIZE, DISPLAY_INPUT_TEST_BTN_SIZE);
    lv_obj_set_pos(btn, DISPLAY_INPUT_TEST_BTN_X, DISPLAY_INPUT_TEST_BTN_Y);
    lv_obj_add_event_cb(btn, input_test_btn_event_cb, LV_EVENT_PRESSED, ctx);
    lv_obj_add_event_cb(btn, input_test_btn_event_cb, LV_EVENT_CLICKED, ctx);
    display_service_set_default_screen_locked(s_input_fixture.home_screen);
    lv_screen_load(s_input_fixture.home_screen);
    lv_obj_update_layout(s_input_fixture.home_screen);

    lv_indev_t *indev = lv_indev_get_next(NULL);
    TEST_ASSERT_NOT_NULL(indev);

    /* Case 1: EXCLUSIVE_LVGL bottom swipe-up cancels bottom app button and drains release on home. */
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "input_test_lvgl",
        .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
        .flags = DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE,
        .exit_request_cb = input_test_exit_cb,
        .user_ctx = ctx,
    }, &s_input_fixture.exclusive));
    s_input_fixture.app_screen = lv_obj_create(NULL);
    TEST_ASSERT_NOT_NULL(s_input_fixture.app_screen);
    lv_obj_t *edge_btn = lv_button_create(s_input_fixture.app_screen);
    TEST_ASSERT_NOT_NULL(edge_btn);
    lv_obj_set_size(edge_btn, DISPLAY_INPUT_TEST_BTN_SIZE, DISPLAY_INPUT_TEST_EDGE_BTN_H);
    lv_obj_set_pos(edge_btn, DISPLAY_INPUT_TEST_BTN_X, DISPLAY_INPUT_TEST_EDGE_BTN_Y);
    lv_obj_add_event_cb(edge_btn, input_test_edge_btn_event_cb, LV_EVENT_CLICKED, ctx);
    TEST_ASSERT_EQUAL(ESP_OK, display_service_session_load_screen_locked(s_input_fixture.exclusive,
                                                                         s_input_fixture.app_screen));
    lv_obj_update_layout(s_input_fixture.app_screen);

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_BOTTOM_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    TEST_ASSERT_EQUAL(1, ctx->exit_requests);
    TEST_ASSERT_EQUAL(0, ctx->last_observer_count);
    TEST_ASSERT_EQUAL(0, ctx->app_edge_clicked_count);

    TEST_ASSERT_EQUAL(ESP_OK, display_service_close(s_input_fixture.exclusive));
    s_input_fixture.exclusive = NULL;
    lv_obj_delete(s_input_fixture.app_screen);
    s_input_fixture.app_screen = NULL;

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(0, ctx->pressed_count);
    TEST_ASSERT_EQUAL(0, ctx->clicked_count);

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(1, ctx->pressed_count);
    TEST_ASSERT_EQUAL(1, ctx->clicked_count);

    /* Case 2: EXCLUSIVE_RAW touch isolation and swipe-up exit release gating. */
    ctx->pressed_count = 0;
    ctx->clicked_count = 0;
    ctx->exit_requests = 0;
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "input_test_raw",
        .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
        .exit_request_cb = input_test_exit_cb,
        .user_ctx = ctx,
    }, &s_input_fixture.exclusive));

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    TEST_ASSERT_EQUAL(1, ctx->last_observer_count);
    TEST_ASSERT_EQUAL(0, ctx->pressed_count);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(0, ctx->clicked_count);

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_BOTTOM_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    TEST_ASSERT_EQUAL(1, ctx->exit_requests);
    TEST_ASSERT_EQUAL(0, ctx->last_observer_count);

    TEST_ASSERT_EQUAL(ESP_OK, display_service_close(s_input_fixture.exclusive));
    s_input_fixture.exclusive = NULL;
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(0, ctx->pressed_count);
    TEST_ASSERT_EQUAL(0, ctx->clicked_count);

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(1, ctx->clicked_count);

    /* Case 3: non-gesture close while pressed drains the touch without clicking home. */
    ctx->pressed_count = 0;
    ctx->clicked_count = 0;
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "input_test_lvgl_mid",
        .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
        .flags = DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE,
    }, &s_input_fixture.exclusive));
    s_input_fixture.app_screen = lv_obj_create(NULL);
    TEST_ASSERT_NOT_NULL(s_input_fixture.app_screen);
    TEST_ASSERT_EQUAL(ESP_OK, display_service_session_load_screen_locked(s_input_fixture.exclusive,
                                                                         s_input_fixture.app_screen));

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    TEST_ASSERT_EQUAL(ESP_OK, display_service_close(s_input_fixture.exclusive));
    s_input_fixture.exclusive = NULL;
    lv_obj_delete(s_input_fixture.app_screen);
    s_input_fixture.app_screen = NULL;

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(0, ctx->pressed_count);
    TEST_ASSERT_EQUAL(0, ctx->clicked_count);

    /* Case 4: idle close keeps the very first tap on home active. */
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "input_test_lvgl_idle",
        .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
        .flags = DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE,
    }, &s_input_fixture.exclusive));
    TEST_ASSERT_EQUAL(ESP_OK, display_service_close(s_input_fixture.exclusive));
    s_input_fixture.exclusive = NULL;

    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, true);
    input_test_step(indev, DISPLAY_INPUT_TEST_CENTER_X, DISPLAY_INPUT_TEST_CENTER_Y, false);
    TEST_ASSERT_EQUAL(1, ctx->clicked_count);

    input_test_cleanup();
}
