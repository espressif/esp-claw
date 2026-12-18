/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_png.h"
#include "claw_test_runner.h"
#include "esp_rom_crc.h"
#include "unity.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PNG_FILE_BYTES       123
#define PNG_MAX_FILE_BYTES   1024
#define PNG_CHUNK_OVERHEAD   12
#define PNG_ADLER_MODULUS    65521U
#define PNG_SCANLINE_BYTES   14
#define PNG_PATH_BYTES       512
#define PNG_DEFLATE_STORED   0x01  // BFINAL bit; BTYPE bits must be 00 for stored blocks

static const uint8_t png_signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
// Filter byte 0 per row, then RGB pixels: red, green / blue, white.
static const uint8_t rgb_scanlines[PNG_SCANLINE_BYTES] = {0, 255, 0, 0, 0, 255, 0, 0, 0, 0, 255, 255, 255, 255};
static const uint8_t gray_scanlines[PNG_SCANLINE_BYTES] = {0, 0, 0, 0, 37, 37, 37, 0, 129, 129, 129, 255, 255, 255};
static const uint8_t yuv_scanlines[PNG_SCANLINE_BYTES] = {0, 255, 0, 0, 255, 74, 74, 0, 0, 0, 0, 255, 255, 255};

static bool cancel(void *ctx)
{
    return --*(unsigned *)ctx == 0;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t adler32(const uint8_t *data, size_t bytes)
{
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < bytes; i++) {
        a = (a + data[i]) % PNG_ADLER_MODULUS;
        b = (b + a) % PNG_ADLER_MODULUS;
    }
    return b << 16 | a;
}

// Decode the file independently of claw_png: chunk CRCs via the ROM CRC-32, then the zlib stream of stored blocks.
static void check_png(const char *path, const uint8_t expected[PNG_SCANLINE_BYTES])
{
    uint8_t file[PNG_MAX_FILE_BYTES], idat[PNG_MAX_FILE_BYTES];
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t size = fread(file, 1, sizeof(file), f);
    fclose(f);
    TEST_ASSERT_EQUAL(PNG_FILE_BYTES, size);
    TEST_ASSERT_EQUAL_MEMORY(png_signature, file, sizeof(png_signature));
    size_t offset = sizeof(png_signature), idat_bytes = 0;
    bool ended = false;
    while (offset < size) {
        TEST_ASSERT(offset + PNG_CHUNK_OVERHEAD <= size);
        uint32_t length = be32(file + offset);
        const uint8_t *type = file + offset + 4;
        TEST_ASSERT(offset + PNG_CHUNK_OVERHEAD + length <= size);
        TEST_ASSERT_EQUAL_HEX32(esp_rom_crc32_le(0, type, length + 4), be32(type + 4 + length));
        if (!memcmp(type, "IDAT", 4)) {
            memcpy(idat + idat_bytes, type + 4, length);
            idat_bytes += length;
        }
        ended = !memcmp(type, "IEND", 4);
        offset += PNG_CHUNK_OVERHEAD + length;
    }
    TEST_ASSERT(ended && offset == size);
    // zlib header, stored blocks (byte-aligned header, LEN/NLEN, payload) until BFINAL, then Adler-32.
    TEST_ASSERT(idat_bytes >= 2 && ((idat[0] << 8) | idat[1]) % 31 == 0);
    uint8_t pixels[PNG_SCANLINE_BYTES];
    size_t at = 2, decoded = 0;
    bool final = false;
    while (!final) {
        TEST_ASSERT(at + 5 <= idat_bytes);
        TEST_ASSERT_EQUAL_HEX8(0, idat[at] & ~PNG_DEFLATE_STORED);
        final = idat[at] & PNG_DEFLATE_STORED;
        uint16_t len = idat[at + 1] | idat[at + 2] << 8, nlen = idat[at + 3] | idat[at + 4] << 8;
        TEST_ASSERT((uint16_t)~nlen == len && decoded + len <= sizeof(pixels) && at + 5 + len <= idat_bytes);
        memcpy(pixels + decoded, idat + at + 5, len);
        decoded += len;
        at += 5 + len;
    }
    TEST_ASSERT(decoded == PNG_SCANLINE_BYTES && at + 4 == idat_bytes);
    TEST_ASSERT_EQUAL_MEMORY(expected, pixels, PNG_SCANLINE_BYTES);
    TEST_ASSERT_EQUAL_HEX32(adler32(pixels, PNG_SCANLINE_BYTES), be32(idat + at));
}

TEST_CASE("png writes exact pixels, enforces byte bounds and cancellation", "[png]")
{
    static const uint8_t rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    static const uint8_t bgr[] = {0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255};
    static const uint8_t rgb565[] = {0, 248, 224, 7, 31, 0, 255, 255};
    static const uint8_t rgb565be[] = {248, 0, 7, 224, 0, 31, 255, 255};
    static const uint8_t gray[] = {0, 37, 129, 255};
    static const uint8_t yuyv[] = {81, 90, 145, 240, 16, 128, 235, 128};
    static const uint8_t uyvy[] = {90, 81, 240, 145, 128, 16, 128, 235};
    const char *root = claw_test_runner_root();
    uint8_t row[12];
    char path[PNG_PATH_BYTES];
    size_t bytes;
    claw_png_config_t config = {.width = 2, .height = 2, .row_buffer = row, .row_capacity = sizeof(row), .max_bytes = PNG_MAX_FILE_BYTES};
    const struct {
        const uint8_t *pixels;
        size_t stride;
    } inputs[] = {
        [CLAW_PNG_RGB565LE] = {rgb565, 4},
        [CLAW_PNG_RGB888] = {rgb, 6},
        [CLAW_PNG_BGR888] = {bgr, 6},
        [CLAW_PNG_RGB565BE] = {rgb565be, 4},
        [CLAW_PNG_GRAY8] = {gray, 2},
        [CLAW_PNG_YUYV] = {yuyv, 4},
        [CLAW_PNG_UYVY] = {uyvy, 4},
    };
    for (int format = CLAW_PNG_RGB565LE; format <= CLAW_PNG_UYVY; ++format) {
        TEST_ASSERT(snprintf(path, sizeof(path), "%s/%d.png", root, format) < (int)sizeof(path));
        config.path = path;
        config.format = format;
        config.pixels = inputs[format].pixels;
        config.stride = inputs[format].stride;
        TEST_ASSERT_EQUAL(ESP_OK, claw_png_write(&config, &bytes));
        TEST_ASSERT_EQUAL(PNG_FILE_BYTES, bytes);
        TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_STATE);
        const uint8_t *expected = format == CLAW_PNG_GRAY8 ? gray_scanlines :
                                  (format == CLAW_PNG_YUYV || format == CLAW_PNG_UYVY) ? yuv_scanlines : rgb_scanlines;
        check_png(path, expected);
    }
    config.width = 1;
    config.format = CLAW_PNG_YUYV;
    config.pixels = yuyv;
    config.stride = 4;
    TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
    config.width = 2;
    config.format = CLAW_PNG_GRAY8;
    config.pixels = gray;
    config.stride = 2;
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/cancelled.png", root) < (int)sizeof(path));
    config.path = path;
    unsigned calls = 3;
    config.ctx = &calls;
    config.cancelled = cancel;
    TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    calls = 4;
    TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    config.cancelled = NULL;
    config.max_bytes = 100;
    TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_SIZE && access(path, F_OK) != 0);
    config.max_bytes = PNG_MAX_FILE_BYTES;
    config.width = UINT32_MAX;
    TEST_ASSERT(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
}
