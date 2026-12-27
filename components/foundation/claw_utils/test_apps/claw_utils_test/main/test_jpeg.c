/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_jpeg.h"
#include "claw_test_runner.h"
#include "unity.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define JPEG_TEST_WIDTH      20  // Not a multiple of the 16-pixel MCU, so edge padding is exercised
#define JPEG_TEST_HEIGHT     18
#define JPEG_TEST_QUALITY    80
#define JPEG_MAX_FILE_BYTES  4096
#define JPEG_PATH_BYTES      512
#define JPEG_SOF0_LENGTH     17

static bool cancel(void *ctx)
{
    return --*(unsigned *)ctx == 0;
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static size_t read_file(const char *path, uint8_t *data, size_t capacity)
{
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t size = fread(data, 1, capacity, f);
    fclose(f);
    return size;
}

// Walk the marker segments, check the frame header, then scan entropy data for unstuffed 0xFF bytes.
static void check_jpeg(const uint8_t *file, size_t size)
{
    TEST_ASSERT(size > 4 && be16(file) == 0xffd8 && be16(file + size - 2) == 0xffd9);
    size_t offset = 2;
    bool frame = false, tables = false;
    while (true) {
        TEST_ASSERT(offset + 4 <= size && file[offset] == 0xff);
        uint8_t marker = file[offset + 1];
        uint16_t length = be16(file + offset + 2);
        TEST_ASSERT(offset + 2 + length <= size);
        const uint8_t *segment = file + offset + 4;
        if (marker == 0xc0) {
            TEST_ASSERT_EQUAL(JPEG_SOF0_LENGTH, length);
            TEST_ASSERT_EQUAL(8, segment[0]);
            TEST_ASSERT_EQUAL(JPEG_TEST_HEIGHT, be16(segment + 1));
            TEST_ASSERT_EQUAL(JPEG_TEST_WIDTH, be16(segment + 3));
            TEST_ASSERT_EQUAL(3, segment[5]);
            frame = true;
        }
        tables |= marker == 0xc4;
        offset += 2 + length;
        if (marker == 0xda) {
            break;
        }
    }
    TEST_ASSERT(frame && tables);
    for (; offset < size - 2; ++offset) {
        if (file[offset] == 0xff) {
            TEST_ASSERT_EQUAL_HEX8(0, file[++offset]);
        }
    }
    TEST_ASSERT_EQUAL(size - 2, offset);
}

TEST_CASE("jpeg writes a baseline stream, enforces byte bounds and cancellation", "[jpeg]")
{
    static uint8_t rgb[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH][3], bgr[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH][3];
    for (int y = 0; y < JPEG_TEST_HEIGHT; ++y) {
        for (int x = 0; x < JPEG_TEST_WIDTH; ++x) {
            uint8_t r = (uint8_t)(x * 12), g = (uint8_t)(y * 14), b = (uint8_t)((x ^ y) * 9);
            rgb[y][x][0] = bgr[y][x][2] = r;
            rgb[y][x][1] = bgr[y][x][1] = g;
            rgb[y][x][2] = bgr[y][x][0] = b;
        }
    }
    const char *root = claw_test_runner_root();
    size_t work_bytes = claw_jpeg_work_bytes(JPEG_TEST_WIDTH);
    TEST_ASSERT(work_bytes > 0 && claw_jpeg_work_bytes(0) == 0);
    uint8_t *work = malloc(work_bytes);
    static uint8_t first[JPEG_MAX_FILE_BYTES], second[JPEG_MAX_FILE_BYTES];
    TEST_ASSERT_NOT_NULL(work);
    char path[JPEG_PATH_BYTES];
    size_t bytes, sizes[2];
    claw_jpeg_config_t config = {
        .width = JPEG_TEST_WIDTH, .height = JPEG_TEST_HEIGHT, .stride = JPEG_TEST_WIDTH * 3,
        .quality = JPEG_TEST_QUALITY, .work_buffer = work, .work_capacity = work_bytes, .max_bytes = JPEG_MAX_FILE_BYTES,
    };
    // The same picture in RGB and BGR order must encode to identical files.
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT(snprintf(path, sizeof(path), "%s/%d.jpg", root, i) < (int)sizeof(path));
        config.path = path;
        config.format = i ? CLAW_JPEG_BGR888 : CLAW_JPEG_RGB888;
        config.pixels = i ? &bgr[0][0][0] : &rgb[0][0][0];
        TEST_ASSERT_EQUAL(ESP_OK, claw_jpeg_write(&config, &bytes));
        size_t again;
        TEST_ASSERT(claw_jpeg_write(&config, &again) == ESP_ERR_INVALID_STATE);
        sizes[i] = read_file(path, i ? second : first, JPEG_MAX_FILE_BYTES);
        TEST_ASSERT_EQUAL(bytes, sizes[i]);
        check_jpeg(i ? second : first, sizes[i]);
    }
    TEST_ASSERT(sizes[0] == sizes[1] && !memcmp(first, second, sizes[0]));

    // Check streaming GRAY8, RGB565BE vs RGB565LE parity, and YUYV vs UYVY parity plus odd-width rejection.
    static uint8_t rgb565le[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH * 2], rgb565be[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH * 2];
    static uint8_t yuyv[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH * 2], uyvy[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH * 2];
    static uint8_t gray[JPEG_TEST_HEIGHT][JPEG_TEST_WIDTH];
    for (int y = 0; y < JPEG_TEST_HEIGHT; ++y) {
        for (int x = 0; x < JPEG_TEST_WIDTH; ++x) {
            uint16_t c = (uint16_t)(((rgb[y][x][0] & 0xF8) << 8) | ((rgb[y][x][1] & 0xFC) << 3) | (rgb[y][x][2] >> 3));
            rgb565le[y][x * 2] = (uint8_t)c;
            rgb565le[y][x * 2 + 1] = (uint8_t)(c >> 8);
            rgb565be[y][x * 2] = (uint8_t)(c >> 8);
            rgb565be[y][x * 2 + 1] = (uint8_t)c;
            gray[y][x] = (uint8_t)((x * 11 + y * 13) & 0xFF);
        }
        for (int x = 0; x < JPEG_TEST_WIDTH; x += 2) {
            uint8_t y0 = (uint8_t)(16 + ((x * 7 + y * 9) % 210)), y1 = (uint8_t)(16 + ((x * 5 + y * 11) % 210));
            uint8_t u = (uint8_t)(64 + ((x * 3 + y * 7) % 128)), v = (uint8_t)(64 + ((x * 9 + y * 5) % 128));
            yuyv[y][x * 2] = y0; yuyv[y][x * 2 + 1] = u; yuyv[y][x * 2 + 2] = y1; yuyv[y][x * 2 + 3] = v;
            uyvy[y][x * 2] = u; uyvy[y][x * 2 + 1] = y0; uyvy[y][x * 2 + 2] = v; uyvy[y][x * 2 + 3] = y1;
        }
    }
    config.stride = JPEG_TEST_WIDTH * 2;
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT(snprintf(path, sizeof(path), "%s/565_%d.jpg", root, i) < (int)sizeof(path));
        config.path = path;
        config.format = i ? CLAW_JPEG_RGB565BE : CLAW_JPEG_RGB565LE;
        config.pixels = i ? &rgb565be[0][0] : &rgb565le[0][0];
        TEST_ASSERT_EQUAL(ESP_OK, claw_jpeg_write(&config, &bytes));
        sizes[i] = read_file(path, i ? second : first, JPEG_MAX_FILE_BYTES);
        TEST_ASSERT_EQUAL(bytes, sizes[i]);
        check_jpeg(i ? second : first, sizes[i]);
    }
    TEST_ASSERT(sizes[0] == sizes[1] && !memcmp(first, second, sizes[0]));
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT(snprintf(path, sizeof(path), "%s/yuv_%d.jpg", root, i) < (int)sizeof(path));
        config.path = path;
        config.format = i ? CLAW_JPEG_UYVY : CLAW_JPEG_YUYV;
        config.pixels = i ? &uyvy[0][0] : &yuyv[0][0];
        TEST_ASSERT_EQUAL(ESP_OK, claw_jpeg_write(&config, &bytes));
        sizes[i] = read_file(path, i ? second : first, JPEG_MAX_FILE_BYTES);
        TEST_ASSERT_EQUAL(bytes, sizes[i]);
        check_jpeg(i ? second : first, sizes[i]);
    }
    TEST_ASSERT(sizes[0] == sizes[1] && !memcmp(first, second, sizes[0]));
    config.width = JPEG_TEST_WIDTH - 1;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
    config.width = JPEG_TEST_WIDTH;

    TEST_ASSERT(snprintf(path, sizeof(path), "%s/gray.jpg", root) < (int)sizeof(path));
    config.path = path;
    config.format = CLAW_JPEG_GRAY8;
    config.pixels = &gray[0][0];
    config.stride = JPEG_TEST_WIDTH;
    TEST_ASSERT_EQUAL(ESP_OK, claw_jpeg_write(&config, &bytes));
    size_t gray_bytes = read_file(path, first, JPEG_MAX_FILE_BYTES);
    TEST_ASSERT_EQUAL(bytes, gray_bytes);
    check_jpeg(first, gray_bytes);

    config.format = CLAW_JPEG_RGB888;
    config.pixels = &rgb[0][0][0];
    config.stride = JPEG_TEST_WIDTH * 3;
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/cancelled.jpg", root) < (int)sizeof(path));
    config.path = path;
    unsigned calls = 2;
    config.ctx = &calls;
    config.cancelled = cancel;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    calls = 4;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    config.cancelled = NULL;
    config.max_bytes = 100;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_INVALID_SIZE && access(path, F_OK) != 0);
    config.max_bytes = JPEG_MAX_FILE_BYTES;
    config.work_capacity = work_bytes - 1;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
    config.work_capacity = work_bytes;
    config.quality = 0;
    TEST_ASSERT(claw_jpeg_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
    free(work);
}
