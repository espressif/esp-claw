/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_ppa.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/lock.h>

#include "soc/soc_caps.h"

#if SOC_PPA_SUPPORTED
#include "claw_lua_module.h"
#include "driver/ppa.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define LUA_IMAGE_PPA_ALIGNMENT 64U
static const char *TAG = "image_ppa";

static _lock_t s_ppa_lock;
static ppa_client_handle_t s_ppa_client;
static bool s_ppa_disabled;

static esp_err_t lua_image_ppa_init_locked(void)
{
    if (s_ppa_client != NULL) {
        return ESP_OK;
    }
    if (s_ppa_disabled) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    const ppa_client_config_t config = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    esp_err_t err = ppa_register_client(&config, &s_ppa_client);
    if (err != ESP_OK) {
        s_ppa_disabled = true;
        ESP_LOGE(TAG, "PPA client init failed: %s", esp_err_to_name(err));
    }
    return err;
}

static bool lua_image_ppa_input_config(lua_image_format_t format, ppa_srm_color_mode_t *color_mode, bool *rgb_swap, bool *byte_swap)
{
    *rgb_swap = false;
    *byte_swap = false;
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        *color_mode = PPA_SRM_COLOR_MODE_RGB565;
        return true;
    case LUA_IMAGE_FORMAT_RGB565BE:
        *color_mode = PPA_SRM_COLOR_MODE_RGB565;
        *byte_swap = true;
        return true;
    case LUA_IMAGE_FORMAT_RGB888:
        *color_mode = PPA_SRM_COLOR_MODE_RGB888;
        *rgb_swap = true;
        return true;
    case LUA_IMAGE_FORMAT_BGR888:
        *color_mode = PPA_SRM_COLOR_MODE_RGB888;
        return true;
    case LUA_IMAGE_FORMAT_GRAY8:
        *color_mode = PPA_SRM_COLOR_MODE_GRAY8;
        return true;
    case LUA_IMAGE_FORMAT_YUYV:
        *color_mode = PPA_SRM_COLOR_MODE_YUV422_YUYV;
        return true;
    case LUA_IMAGE_FORMAT_UYVY:
        *color_mode = PPA_SRM_COLOR_MODE_YUV422_UYVY;
        return true;
    default:
        return false;
    }
}

static bool lua_image_ppa_output_config(lua_image_format_t format, ppa_srm_color_mode_t *color_mode)
{
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        *color_mode = PPA_SRM_COLOR_MODE_RGB565;
        return true;
    case LUA_IMAGE_FORMAT_BGR888:
        *color_mode = PPA_SRM_COLOR_MODE_RGB888;
        return true;
    case LUA_IMAGE_FORMAT_GRAY8:
        *color_mode = PPA_SRM_COLOR_MODE_GRAY8;
        return true;
    default:
        return false;
    }
}

static bool lua_image_ppa_scale(int source, int target, uint16_t *scale_q4)
{
    uint64_t scaled_target = (uint64_t)(uint32_t)target * 16U;
    uint64_t scale = scaled_target / (uint32_t)source;
    if (scaled_target % (uint32_t)source != 0 || scale == 0 || scale >= 4096U) {
        return false;
    }
    *scale_q4 = (uint16_t)scale;
    return true;
}

/* Convert, crop to block, scale, rotate (PPA counter-clockwise) and mirror into a dst_width x dst_height output. */
static esp_err_t lua_image_ppa_run(lua_State *L, const lua_image_source_t *src, const lua_image_rect_t *block, ppa_srm_rotation_angle_t rotation,
                                   bool mirror_x, bool mirror_y, lua_image_format_t dst_format, int dst_width, int dst_height, lua_image_view_t *out)
{
    ppa_srm_color_mode_t in_mode;
    ppa_srm_color_mode_t out_mode;
    bool rgb_swap;
    bool byte_swap;
    uint16_t scale_x;
    uint16_t scale_y;
    size_t output_bytes;
    size_t allocated_bytes;
    uint8_t *output;

    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (src == NULL || src->data == NULL || src->width <= 0 || src->height <= 0 || dst_width <= 0 || dst_height <= 0 ||
            !lua_image_ppa_input_config(src->format, &in_mode, &rgb_swap, &byte_swap) ||
            !lua_image_ppa_output_config(dst_format, &out_mode)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    size_t in_bpp = lua_image_format_bytes_per_pixel(src->format);
    size_t out_bpp = lua_image_format_bytes_per_pixel(dst_format);
    /* RGB-to-gray coefficients are global PPA state, so only gray pass-through is safe here. */
    if (dst_format == LUA_IMAGE_FORMAT_GRAY8 && src->format != LUA_IMAGE_FORMAT_GRAY8) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (block->x < 0 || block->y < 0 || block->width <= 0 || block->height <= 0 || block->x > src->width - block->width ||
            block->y > src->height - block->height) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The scale applies to the block before rotation, so 90 and 270 map block width onto output height. */
    bool swap = rotation == PPA_SRM_ROTATION_ANGLE_90 || rotation == PPA_SRM_ROTATION_ANGLE_270;
    if (((src->format == LUA_IMAGE_FORMAT_UYVY || src->format == LUA_IMAGE_FORMAT_YUYV) && ((src->width | block->x | block->width) & 1) != 0) ||
            !lua_image_ppa_scale(block->width, swap ? dst_height : dst_width, &scale_x) ||
            !lua_image_ppa_scale(block->height, swap ? dst_width : dst_height, &scale_y)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if ((size_t)src->width > SIZE_MAX / (size_t)src->height / in_bpp || (size_t)dst_width > SIZE_MAX / (size_t)dst_height / out_bpp ||
            (size_t)dst_width > LUA_IMAGE_MAX_PIXELS / (size_t)dst_height) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t input_bytes = (size_t)src->width * (size_t)src->height * in_bpp;
    output_bytes = (size_t)dst_width * (size_t)dst_height * out_bpp;
    if (input_bytes > UINT32_MAX || output_bytes > UINT32_MAX - (LUA_IMAGE_PPA_ALIGNMENT - 1) || src->bytes < input_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    allocated_bytes = (output_bytes + LUA_IMAGE_PPA_ALIGNMENT - 1) & ~(LUA_IMAGE_PPA_ALIGNMENT - 1);
    // Allocate before taking the PPA lock: collecting garbage may run a finalizer that uses the PPA.
    output = claw_lua_alloc_native(L, allocated_bytes, LUA_IMAGE_PPA_ALIGNMENT, LUA_IMAGE_FRAME_CAPS | MALLOC_CAP_DMA);
    if (output == NULL) {
        return ESP_ERR_NO_MEM;
    }
    _lock_acquire(&s_ppa_lock);
    esp_err_t err = lua_image_ppa_init_locked();
    if (err == ESP_OK) {
        const ppa_srm_oper_config_t config = {
            .in = {
                .buffer = src->data,
                .pic_w = (uint32_t)src->width,
                .pic_h = (uint32_t)src->height,
                .block_w = (uint32_t)block->width,
                .block_h = (uint32_t)block->height,
                .block_offset_x = (uint32_t)block->x,
                .block_offset_y = (uint32_t)block->y,
                .srm_cm = in_mode,
                .yuv_range = PPA_COLOR_RANGE_LIMIT,
                .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601,
            },
            .out = {
                .buffer = output,
                .buffer_size = (uint32_t)allocated_bytes,
                .pic_w = (uint32_t)dst_width,
                .pic_h = (uint32_t)dst_height,
                .srm_cm = out_mode,
            },
            .rotation_angle = rotation,
            .scale_x = (float)scale_x / 16.0f,
            .scale_y = (float)scale_y / 16.0f,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
            .rgb_swap = rgb_swap,
            .byte_swap = byte_swap,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        err = ppa_do_scale_rotate_mirror(s_ppa_client, &config);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PPA transform failed, using CPU: %s", esp_err_to_name(err));
        free(output);
    } else {
        out->data = output;
        out->bytes = output_bytes;
        out->width = dst_width;
        out->height = dst_height;
        out->format = dst_format;
        out->owned = true;
        strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
    }
    _lock_release(&s_ppa_lock);
    return err;
}

esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format, int dst_width, int dst_height,
                                  lua_image_view_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (src == NULL) {
        memset(out, 0, sizeof(*out));
        return ESP_ERR_NOT_SUPPORTED;
    }
    const lua_image_rect_t block = {.width = src->width, .height = src->height};
    return lua_image_ppa_run(L, src, &block, PPA_SRM_ROTATION_ANGLE_0, false, false, dst_format, dst_width, dst_height, out);
}

esp_err_t lua_image_ppa_srm(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *params, lua_image_view_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (src == NULL || params == NULL) {
        memset(out, 0, sizeof(*out));
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (params->angle != 0 && params->angle != 90 && params->angle != 180 && params->angle != 270) {
        memset(out, 0, sizeof(*out));
        return ESP_ERR_INVALID_ARG;
    }
    /* Callers rotate clockwise; PPA angles are counter-clockwise. */
    ppa_srm_rotation_angle_t rotation = params->angle == 90 ? PPA_SRM_ROTATION_ANGLE_270 :
                                        params->angle == 180 ? PPA_SRM_ROTATION_ANGLE_180 :
                                        params->angle == 270 ? PPA_SRM_ROTATION_ANGLE_90 : PPA_SRM_ROTATION_ANGLE_0;
    return lua_image_ppa_run(L, src, &params->crop, rotation, params->flip_x, params->flip_y, params->dst_format,
                             params->dst_width, params->dst_height, out);
}
#else
esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format, int dst_width, int dst_height,
                                  lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)dst_format;
    (void)dst_width;
    (void)dst_height;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t lua_image_ppa_srm(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *params, lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)params;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    return ESP_ERR_NOT_SUPPORTED;
}
#endif
