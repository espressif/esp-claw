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

void claw_test_case_teardown(void)
{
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

    // A frame drawn across a suspend is still shown, but neither it nor a buffer handed back after one is trusted,
    // even when it is the same buffer.
    for (int across = 1; across >= 0; --across) {
        TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
            0
        }, false));
        TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(display_canvas(screen), 0, 0, DISPLAY_ROW_WIDTH, 1, &paint));
        if (across) {
            display_test_raw_suspend();
        }
        TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
        if (!across) {
            display_test_raw_suspend();
        }
        memset(frames, 0xAA, sizeof(frames));
        TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, false, (canvas2d_color_t) {
            0
        }, false));
        TEST_ASSERT_TRUE(display_frame_lost(screen));
        TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, true, &updated));
        TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
        TEST_ASSERT_EACH_EQUAL_HEX8(0, pixels, DISPLAY_ROW_BYTES);
    }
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
