/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_accel.h"

#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "soc/soc_caps.h"
#endif

#if defined(ESP_PLATFORM) && SOC_PPA_SUPPORTED
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_log.h"

static const char *TAG = "display_accel";

/* Below this many target pixels the engine setup and cache maintenance cost more than a CPU copy. */
#define ACCEL_MIN_PIXELS (64 * 64)

struct display_accel_t {
    ppa_client_handle_t srm;
    bool failed; /* an engine error disables it rather than failing and logging every frame */
};

esp_err_t display_accel_create(display_accel_handle_t *ret_accel)
{
    if (ret_accel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_accel = NULL;
    display_accel_handle_t accel = calloc(1, sizeof(*accel));
    if (accel == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ppa_register_client(&(ppa_client_config_t) {
        .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1
    },
    &accel->srm);
    if (err != ESP_OK) {
        free(accel);
        return err;
    }
    *ret_accel = accel;
    return ESP_OK;
}

void display_accel_delete(display_accel_handle_t accel)
{
    if (accel == NULL) {
        return;
    }
    ppa_unregister_client(accel->srm);
    free(accel);
}

esp_err_t display_accel_copy(void *ctx, const canvas2d_accel_copy_t *copy)
{
    display_accel_handle_t accel = ctx;
    if (accel == NULL || copy == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t bpp = 2, row_bytes = (size_t)copy->dst_width * bpp, target_bytes = row_bytes * (size_t)copy->dst_height;
    /* The engine-written target must start and end on the cache lines that back it. */
    const size_t line = esp_cache_get_line_size_by_addr(copy->dst), mask = line ? line - 1 : 0;
    if (accel->failed || copy->format != CANVAS2D_FORMAT_RGB565 ||
            (int64_t)copy->width * copy->height * copy->scale * copy->scale < ACCEL_MIN_PIXELS ||
            ((uintptr_t)copy->dst & mask) != 0 || (target_bytes & mask) != 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* The driver invalidates the target rows before writing them; flush CPU drawing there first so it survives. */
    uint8_t *rows = copy->dst + (size_t)copy->dst_y * row_bytes;
    esp_err_t err = esp_cache_msync(rows, row_bytes * (size_t)(copy->height * copy->scale),
                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (err != ESP_OK) {
        return err;
    }
    const ppa_srm_oper_config_t operation = {
        .in = {
            .buffer = copy->src, .pic_w = (uint32_t)copy->src_width, .pic_h = (uint32_t)copy->src_height,
            .block_w = (uint32_t)copy->width, .block_h = (uint32_t)copy->height,
            .block_offset_x = (uint32_t)copy->src_x, .block_offset_y = (uint32_t)copy->src_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = copy->dst, .buffer_size = (uint32_t)target_bytes,
            .pic_w = (uint32_t)copy->dst_width, .pic_h = (uint32_t)copy->dst_height,
            .block_offset_x = (uint32_t)copy->dst_x, .block_offset_y = (uint32_t)copy->dst_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)copy->scale, .scale_y = (float)copy->scale,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    err = ppa_do_scale_rotate_mirror(accel->srm, &operation);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PPA copy failed, using software copies: %s", esp_err_to_name(err));
        accel->failed = true;
    }
    return err;
}

#else

esp_err_t display_accel_create(display_accel_handle_t *ret_accel)
{
    if (ret_accel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_accel = NULL;
    return ESP_ERR_NOT_SUPPORTED;
}

void display_accel_delete(display_accel_handle_t accel)
{
    (void)accel;
}

esp_err_t display_accel_copy(void *ctx, const canvas2d_accel_copy_t *copy)
{
    (void)ctx;
    (void)copy;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
