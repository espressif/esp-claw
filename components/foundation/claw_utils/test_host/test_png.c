/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_png.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static bool cancel(void *ctx)
{
    return --*(unsigned *)ctx == 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    static const uint8_t rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    static const uint8_t bgr[] = {0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255};
    static const uint8_t rgb565[] = {0, 248, 224, 7, 31, 0, 255, 255};
    static const uint8_t rgb565be[] = {248, 0, 7, 224, 0, 31, 255, 255};
    static const uint8_t gray[] = {0, 37, 129, 255};
    uint8_t row[12]; char path[128]; size_t bytes;
    claw_png_config_t config = {.width = 2, .height = 2, .row_buffer = row, .row_capacity = sizeof(row), .max_bytes = 1024};
    const struct {
        const uint8_t *pixels;
        size_t stride;
    } inputs[] = {
        [CLAW_PNG_RGB565LE] = {rgb565, 4},
        [CLAW_PNG_RGB888] = {rgb, 6},
        [CLAW_PNG_BGR888] = {bgr, 6},
        [CLAW_PNG_RGB565BE] = {rgb565be, 4},
        [CLAW_PNG_GRAY8] = {gray, 2},
    };
    for (int format = CLAW_PNG_RGB565LE; format <= CLAW_PNG_GRAY8; ++format) {
        snprintf(path, sizeof(path), "%s/%d.png", argv[1], format);
        config.path = path;
        config.format = format;
        config.pixels = inputs[format].pixels;
        config.stride = inputs[format].stride;
        assert(claw_png_write(&config, &bytes) == ESP_OK && bytes == 123);
        assert(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_STATE);
    }
    snprintf(path, sizeof(path), "%s/cancelled.png", argv[1]); config.path = path;
    unsigned calls = 3; config.ctx = &calls; config.cancelled = cancel;
    assert(claw_png_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    calls = 4;
    assert(claw_png_write(&config, &bytes) == ESP_ERR_NOT_FINISHED && access(path, F_OK) != 0);
    config.cancelled = NULL; config.max_bytes = 100;
    assert(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_SIZE && access(path, F_OK) != 0);
    config.max_bytes = 1024; config.width = UINT32_MAX;
    assert(claw_png_write(&config, &bytes) == ESP_ERR_INVALID_ARG);
    return 0;
}
