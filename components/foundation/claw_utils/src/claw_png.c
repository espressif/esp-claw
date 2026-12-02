/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_png.h"
#include "claw_utils_file.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PNG_FIXED_BYTES 75
#define PNG_ROW_OVERHEAD 18
#define PNG_DEFLATE_MAX 65535

static void png_u32(uint8_t *out, uint32_t value)
{
    out[0] = value >> 24; out[1] = value >> 16; out[2] = value >> 8; out[3] = value;
}

static uint32_t png_crc(uint32_t crc, const uint8_t *data, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
        }
    }
    return crc;
}

static bool png_chunk(FILE *file, const char *type, const uint8_t *data, size_t bytes)
{
    uint8_t word[4];
    png_u32(word, (uint32_t)bytes);
    uint32_t crc = png_crc(png_crc(UINT32_MAX, (const uint8_t *)type, 4), data, bytes) ^ UINT32_MAX;
    if (fwrite(word, 1, 4, file) != 4 || fwrite(type, 1, 4, file) != 4 || (bytes && fwrite(data, 1, bytes, file) != bytes)) {
        return false;
    }
    png_u32(word, crc);
    return fwrite(word, 1, 4, file) == 4;
}

static void png_row(const claw_png_config_t *config, uint32_t y)
{
    uint8_t *row = config->row_buffer;
    size_t bytes = (size_t)config->width * 3 + 1;
    row[0] = y + 1 == config->height ? 1 : 0; // Stored block, byte-aligned.
    row[1] = bytes; row[2] = bytes >> 8;
    uint16_t complement = ~(uint16_t)bytes;
    row[3] = complement; row[4] = complement >> 8; row[5] = 0; // PNG filter none.
    const uint8_t *source = config->pixels + config->stride * y;
    for (uint32_t x = 0; x < config->width; ++x) {
        uint8_t *pixel = row + 6 + (size_t)x * 3;
        if (config->format == CLAW_PNG_RGB565LE || config->format == CLAW_PNG_RGB565BE) {
            const uint8_t *input = source + (size_t)x * 2;
            uint16_t color = config->format == CLAW_PNG_RGB565LE ?
                             input[0] | ((uint16_t)input[1] << 8) :
                             input[1] | ((uint16_t)input[0] << 8);
            unsigned r = color >> 11, g = (color >> 5) & 63, b = color & 31;
            pixel[0] = (r << 3) | (r >> 2); pixel[1] = (g << 2) | (g >> 4); pixel[2] = (b << 3) | (b >> 2);
        } else if (config->format == CLAW_PNG_GRAY8) {
            pixel[0] = source[x];
            pixel[1] = source[x];
            pixel[2] = source[x];
        } else {
            const uint8_t *input = source + (size_t)x * 3;
            pixel[0] = input[config->format == CLAW_PNG_BGR888 ? 2 : 0];
            pixel[1] = input[1]; pixel[2] = input[config->format == CLAW_PNG_BGR888 ? 0 : 2];
        }
    }
}

esp_err_t claw_png_write(const claw_png_config_t *config, size_t *bytes)
{
    if (bytes) {
        *bytes = 0;
    }
    if (!config || !bytes || !config->path || !config->pixels || !config->row_buffer || !config->width || !config->height ||
            config->format < CLAW_PNG_RGB565LE || config->format > CLAW_PNG_GRAY8 || config->width > (PNG_DEFLATE_MAX - 1) / 3 ||
            config->row_capacity < (size_t)config->width * 3 + 6) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t pixel_bytes = 3;
    if (config->format == CLAW_PNG_RGB565LE || config->format == CLAW_PNG_RGB565BE) {
        pixel_bytes = 2;
    } else if (config->format == CLAW_PNG_GRAY8) {
        pixel_bytes = 1;
    }
    if (config->stride < (size_t)config->width * pixel_bytes ||
            config->height > SIZE_MAX / config->stride) {
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t total = PNG_FIXED_BYTES + (uint64_t)config->height * (PNG_ROW_OVERHEAD + (uint64_t)config->width * 3);
    if (total > config->max_bytes || total > SIZE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (config->cancelled && config->cancelled(config->ctx)) {
        return ESP_ERR_NOT_FINISHED;
    }
    FILE *file = claw_utils_file_create_exclusive(config->path);
    if (!file) {
        return errno == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    static const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    static const uint8_t zlib[] = {0x78, 0x01};
    uint8_t header[13] = {0};
    png_u32(header, config->width); png_u32(header + 4, config->height); header[8] = 8; header[9] = 2;
    bool ok = fwrite(signature, 1, sizeof(signature), file) == sizeof(signature) &&
              png_chunk(file, "IHDR", header, sizeof(header)) && png_chunk(file, "IDAT", zlib, sizeof(zlib));
    esp_err_t error = ESP_FAIL;
    uint32_t a = 1, b = 0;
    for (uint32_t y = 0; ok && y < config->height; ++y) {
        if (config->cancelled && config->cancelled(config->ctx)) {
            error = ESP_ERR_NOT_FINISHED;
            ok = false;
            break;
        }
        png_row(config, y);
        size_t row_bytes = (size_t)config->width * 3 + 1;
        for (size_t i = 0; i < row_bytes; ++i) {
            a = (a + config->row_buffer[5 + i]) % 65521;
            b = (b + a) % 65521;
        }
        ok = png_chunk(file, "IDAT", config->row_buffer, row_bytes + 5);
    }
    uint8_t adler[4]; png_u32(adler, (b << 16) | a);
    if (ok) {
        ok = png_chunk(file, "IDAT", adler, sizeof(adler)) && png_chunk(file, "IEND", NULL, 0);
    }
    if (ok && (fflush(file) || fsync(fileno(file)))) {
        ok = false;
    }
    if (fclose(file)) {
        ok = false;
    }
    if (ok && config->cancelled && config->cancelled(config->ctx)) {
        error = ESP_ERR_NOT_FINISHED;
        ok = false;
    }
    if (!ok) {
        unlink(config->path);
        return error;
    }
    *bytes = (size_t)total;
    return ESP_OK;
}
