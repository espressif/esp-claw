/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_core.h"

#include <stdlib.h>
#include <string.h>
#include "display_accel.h"
#include "display_diff.h"
#include "display_dirty.h"
#include "display_presenter.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display_core";

#define DISPLAY_OWNED_FRAMES 2                     /* most framebuffers a display allocates itself */
#define DISPLAY_FRAME_SLOTS 3                      /* most framebuffers a display draws through */
#define DISPLAY_DIRTY_HISTORY (DISPLAY_FRAME_SLOTS - 1)
#define DISPLAY_YIELD_INTERVAL_US 100000           /* longest a render loop runs before sleeping one tick */

_Static_assert(DISPLAY_DIRTY_RECT_CAPACITY <= DISPLAY_PRESENTER_MAX_BLITS, "a frame's dirty rectangles must fit one presenter batch");

/* A framebuffer and the presented frame it holds, so a buffer that comes back to be drawn can catch up. */
typedef struct {
    uint8_t *pixels;
    uint32_t frame; /* number of the presented frame it holds; 0 is the black start image */
    bool known;     /* false while its content is not one of our frames */
} display_frame_slot_t;

struct display_t {
    display_config_t config;
    TaskHandle_t owner_task;
    size_t framebuffer_bytes;
    uint8_t *framebuffers[DISPLAY_OWNED_FRAMES]; /* owned buffers; unused when drawing into the panel's own */
    uint8_t *draw, *visible;  /* buffer being drawn and the last presented one, NULL before the first present */
    bool panel_frames;        /* draw and visible are borrowed panel framebuffers switched on present */
    bool frame_active, panel_initialized;
    bool frame_lost; /* The active frame started from black instead of the presented image */
    int64_t frame_started_us, yielded_us;
    display_dirty_region_t dirty;
    display_dirty_region_t history[DISPLAY_DIRTY_HISTORY]; /* dirty areas of the latest presented frames, newest first */
    display_frame_slot_t slots[DISPLAY_FRAME_SLOTS];
    uint32_t presented;       /* frames presented so far */
    canvas2d_handle_t canvas;
    display_accel_handle_t accel;
    display_presenter_handle_t presenter; /* sends one owned buffer while the other is drawn; NULL sends inline */
    display_stats_t stats;
};

static bool display_is_owner(display_handle_t handle)
{
    return handle != NULL && handle->owner_task != NULL && handle->owner_task == xTaskGetCurrentTaskHandle();
}

static size_t display_bytes_per_pixel(display_pixel_format_t format)
{
    return format == DISPLAY_PIXEL_FORMAT_RGB565 ? 2 : format == DISPLAY_PIXEL_FORMAT_RGB888 ? 3 : 0;
}

static void display_mark_dirty(void *ctx, int x, int y, int width, int height)
{
    display_dirty_mark(ctx, x, y, width, height);
}

static void display_free(display_handle_t handle)
{
    display_presenter_delete(handle->presenter);
    handle->presenter = NULL;
    canvas2d_delete(handle->canvas);
    display_accel_delete(handle->accel);
    for (uint8_t i = 0; i < DISPLAY_OWNED_FRAMES; ++i) {
        heap_caps_free(handle->framebuffers[i]);
    }
    free(handle);
}

/* Prefer drawing straight into the panel's switchable framebuffers; otherwise allocate our own. */
static esp_err_t display_alloc_framebuffers(display_handle_t handle)
{
    display_service_raw_frame_t panel;
    uint8_t panel_count = handle->config.info.raw_frame_count;
    if (panel_count >= 2 && panel_count <= DISPLAY_FRAME_SLOTS &&
            display_service_session_raw_frame_acquire(handle->config.session, &panel) == ESP_OK) {
        handle->panel_frames = true;
        handle->config.framebuffer_count = panel_count;
        handle->draw = panel.pixels;
        return ESP_OK;
    }
    for (uint8_t i = 0; i < handle->config.framebuffer_count; ++i) {
        handle->framebuffers[i] = heap_caps_aligned_alloc(16, handle->framebuffer_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (handle->framebuffers[i] == NULL && i > 0) {
            ESP_LOGW(TAG, "second framebuffer does not fit (%u bytes); using one", (unsigned)handle->framebuffer_bytes);
            handle->config.framebuffer_count = i;
            break;
        }
        if (handle->framebuffers[i] == NULL) {
            ESP_LOGE(TAG, "framebuffer allocation failed: %u bytes", (unsigned)handle->framebuffer_bytes);
            return ESP_ERR_NO_MEM;
        }
        memset(handle->framebuffers[i], 0, handle->framebuffer_bytes);
        handle->slots[i] = (display_frame_slot_t) {
            .pixels = handle->framebuffers[i], .known = true
        };
    }
    handle->stats.framebuffer_bytes = handle->framebuffer_bytes * handle->config.framebuffer_count;
    handle->draw = handle->framebuffers[handle->config.framebuffer_count - 1];
    return ESP_OK;
}

/* Slot of a framebuffer; panel buffers get one, with unknown content, the first time they are handed out. */
static display_frame_slot_t *display_frame_slot(display_handle_t handle, uint8_t *pixels)
{
    for (size_t i = 0; i < DISPLAY_FRAME_SLOTS; ++i) {
        if (handle->slots[i].pixels == pixels) {
            return &handle->slots[i];
        }
    }
    for (size_t i = 0; i < DISPLAY_FRAME_SLOTS; ++i) {
        if (handle->slots[i].pixels == NULL) {
            handle->slots[i] = (display_frame_slot_t) {
                .pixels = pixels
            };
            return &handle->slots[i];
        }
    }
    return NULL;
}

static void display_copy_region(display_handle_t handle, const display_dirty_region_t *region)
{
    size_t bpp = display_bytes_per_pixel(handle->config.pixel_format);
    size_t stride = (size_t)handle->config.info.width * bpp;
    for (size_t i = 0; i < region->count; ++i) {
        const display_dirty_rect_t *rect = &region->rects[i];
        size_t offset = (size_t)rect->y * stride + (size_t)rect->x * bpp;
        uint8_t *dst = handle->draw + offset;
        const uint8_t *src = handle->visible + offset;
        size_t row_bytes = (size_t)rect->width * bpp;
        if (row_bytes == stride) {
            memcpy(dst, src, row_bytes * (size_t)rect->height);
        } else {
            for (int row = 0; row < rect->height; ++row) {
                memcpy(dst + (size_t)row * stride, src + (size_t)row * stride, row_bytes);
            }
        }
    }
}

/* After a failed RAW call the panel or a lent buffer may hold pixels from a lost transfer. */
static void display_invalidate_output(display_handle_t handle)
{
    handle->panel_initialized = false;
    if (handle->panel_frames) {
        for (size_t i = 0; i < DISPLAY_FRAME_SLOTS; ++i) {
            handle->slots[i].known = false;
        }
    }
}

/* Bring the draw buffer up to the last presented image: replay the areas changed since it was last drawn. */
static void display_sync_draw(display_handle_t handle)
{
    display_frame_slot_t *slot = display_frame_slot(handle, handle->draw);
    if (slot != NULL && slot->known && slot->frame == handle->presented) {
        return;
    }
    const display_frame_slot_t *shown = handle->visible != NULL ? display_frame_slot(handle, handle->visible) : NULL;
    if (shown == NULL || !shown->known || handle->visible == handle->draw) {
        /* Borrowed panel buffers hold an earlier UI; start from black like freshly allocated ones. */
        memset(handle->draw, 0, handle->framebuffer_bytes);
        handle->frame_lost = true;
        return;
    }
    display_dirty_region_t region;
    display_dirty_clear(&region);
    uint32_t age = slot != NULL && slot->known ? handle->presented - slot->frame : UINT32_MAX;
    if (age <= DISPLAY_DIRTY_HISTORY) {
        for (uint32_t i = 0; i < age; ++i) {
            for (size_t r = 0; r < handle->history[i].count; ++r) {
                const display_dirty_rect_t *rect = &handle->history[i].rects[r];
                display_dirty_mark(&region, rect->x, rect->y, rect->width, rect->height);
            }
        }
    } else {
        display_dirty_mark(&region, 0, 0, handle->config.info.width, handle->config.info.height);
    }
    int64_t started_us = esp_timer_get_time();
    display_copy_region(handle, &region);
    handle->stats.sync_us = (uint32_t)(esp_timer_get_time() - started_us);
    /* The buffer now holds the presented image; a frame that ends without drawing must not replay it again. */
    if (slot != NULL) {
        slot->frame = handle->presented;
        slot->known = true;
    }
}

esp_err_t display_create(const display_config_t *config, display_handle_t *ret_handle)
{
    if (config == NULL || ret_handle == NULL || config->session == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    const size_t bpp = display_bytes_per_pixel(config->pixel_format);
    const size_t width = config->info.width, height = config->info.height;
    if (bpp == 0 || width == 0 || height == 0 || config->framebuffer_count < 1 || config->framebuffer_count > 2 ||
            config->info.bits_per_pixel != bpp * 8 || width > SIZE_MAX / height || width * height > SIZE_MAX / bpp ||
            width * height * bpp > SIZE_MAX / config->framebuffer_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!display_service_session_is_valid(config->session)) {
        return ESP_ERR_INVALID_STATE;
    }
    display_handle_t handle = calloc(1, sizeof(*handle));
    if (handle == NULL) {
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    handle->owner_task = xTaskGetCurrentTaskHandle();
    handle->framebuffer_bytes = width * height * bpp;
    esp_err_t err = display_alloc_framebuffers(handle);
    if (err != ESP_OK) {
        display_free(handle);
        return err;
    }
    if (display_accel_create(&handle->accel) != ESP_OK) {
        handle->accel = NULL;
    }
    if (!handle->panel_frames && handle->config.framebuffer_count == DISPLAY_OWNED_FRAMES &&
            display_presenter_create(handle->config.session, &handle->presenter) != ESP_OK) {
        handle->presenter = NULL;
    }
    display_dirty_clear(&handle->dirty);
    err = canvas2d_create(&(canvas2d_config_t) {
        .pixels = handle->draw, .width = (int)width, .height = (int)height,
        .stride = width * bpp, .format = bpp == 2 ? CANVAS2D_FORMAT_RGB565 : CANVAS2D_FORMAT_BGR888,
        .dirty_cb = display_mark_dirty, .dirty_ctx = &handle->dirty,
        .accel_copy = handle->accel ? display_accel_copy : NULL, .accel_ctx = handle->accel,
    }, &handle->canvas);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "canvas creation failed: %s", esp_err_to_name(err));
        display_free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

esp_err_t display_delete(display_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->owner_task != NULL && !display_is_owner(handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    /* The last frame may still be sending through the session. */
    display_presenter_delete(handle->presenter);
    handle->presenter = NULL;
    if (display_service_session_is_valid(handle->config.session)) {
        esp_err_t err = display_service_close(handle->config.session);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "display session close failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    display_free(handle);
    return ESP_OK;
}

esp_err_t display_detach_for_cleanup(display_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!display_is_owner(handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->frame_active = false;
    handle->owner_task = NULL;
    return ESP_OK;
}

esp_err_t display_begin(display_handle_t handle, bool clear, canvas2d_color_t color, bool discard)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!display_is_owner(handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (handle->frame_active) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->frame_started_us = esp_timer_get_time();
    handle->stats.sync_us = 0;
    handle->frame_lost = false;
    if (handle->panel_frames) {
        display_service_raw_frame_t panel;
        esp_err_t err = display_service_session_raw_frame_acquire(handle->config.session, &panel);
        if (err != ESP_OK) {
            display_invalidate_output(handle);
            return err;
        }
        if (panel.pixels != handle->draw) {
            /* A different buffer after a failed lookup may hold unknown pixels. */
            display_invalidate_output(handle);
        }
        handle->draw = panel.pixels;
    }
    if (!discard && (!clear || color.a != 255)) {
        display_sync_draw(handle);
    }
    esp_err_t err = canvas2d_begin(handle->canvas, handle->draw);
    if (err != ESP_OK) {
        return err;
    }
    handle->frame_active = true;
    display_dirty_clear(&handle->dirty);
    if (clear) {
        canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
        paint.color = color;
        return canvas2d_fill_rect(handle->canvas, 0, 0, (float)handle->config.info.width,
                                  (float)handle->config.info.height, &paint);
    }
    return ESP_OK;
}

/* Align the windows before selecting pixels from the complete rendered buffer.
 * Merge intersecting scan rows so transmission always progresses down the panel. */
static size_t display_align_scan_rects(const display_service_info_t *info, const display_dirty_rect_t *rects,
                                       size_t count, display_dirty_rect_t *aligned)
{
    const int ax = info->raw_x_alignment ? info->raw_x_alignment : 1;
    const int ay = info->raw_y_alignment ? info->raw_y_alignment : 1;
    for (size_t i = 0; i < count; ++i) {
        const display_dirty_rect_t *rect = &rects[i];
        const int left = rect->x / ax * ax;
        const int top = rect->y / ay * ay;
        int right = (rect->x + rect->width + ax - 1) / ax * ax;
        int bottom = (rect->y + rect->height + ay - 1) / ay * ay;
        right = right < info->width ? right : info->width;
        bottom = bottom < info->height ? bottom : info->height;
        size_t j = i;
        while (j > 0 && aligned[j - 1].y > top) {
            aligned[j] = aligned[j - 1];
            --j;
        }
        aligned[j] = (display_dirty_rect_t) {
            .x = left, .y = top, .width = right - left, .height = bottom - top
        };
    }
    size_t merged = 0;
    for (size_t i = 0; i < count; ++i) {
        display_dirty_rect_t rect = aligned[i];
        display_dirty_rect_t *prev = merged ? &aligned[merged - 1] : NULL;
        if (prev && rect.y < prev->y + prev->height) {
            const int left = prev->x < rect.x ? prev->x : rect.x;
            const int right = prev->x + prev->width > rect.x + rect.width ? prev->x + prev->width : rect.x + rect.width;
            const int bottom = prev->y + prev->height > rect.y + rect.height ? prev->y + prev->height : rect.y + rect.height;
            *prev = (display_dirty_rect_t) {
                .x = left, .y = prev->y, .width = right - left, .height = bottom - prev->y
            };
        } else {
            aligned[merged++] = rect;
        }
    }
    return merged;
}

/* Copy the drawn rectangles to the panel; with a presenter this returns once they are queued behind the last frame. */
static esp_err_t display_submit(display_handle_t handle, const display_dirty_rect_t *rects, size_t count)
{
    const size_t bpp = display_bytes_per_pixel(handle->config.pixel_format);
    const display_service_info_t *info = &handle->config.info;
    const size_t stride = (size_t)info->width * bpp;
    display_dirty_rect_t aligned[DISPLAY_DIRTY_RECT_CAPACITY];
    if (info->raw_x_alignment > 1 || info->raw_y_alignment > 1) {
        count = display_align_scan_rects(info, rects, count, aligned);
        rects = aligned;
    }
    display_service_raw_blit_t blits[DISPLAY_DIRTY_RECT_CAPACITY];
    for (size_t i = 0; i < count; ++i) {
        const display_dirty_rect_t *rect = &rects[i];
        blits[i] = (display_service_raw_blit_t) {
            .x_start = rect->x, .y_start = rect->y, .x_end = rect->x + rect->width, .y_end = rect->y + rect->height,
            .frame_buffer = handle->draw + (size_t)rect->y * stride + (size_t)rect->x * bpp,
            .stride_bytes = stride, .wait = true,
            .starts_frame = (i == 0),
        };
        handle->stats.submitted_bytes += (size_t)rect->width * rect->height * bpp;
    }
    if (handle->presenter != NULL) {
        return display_presenter_submit(handle->presenter, blits, count);
    }
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < count && err == ESP_OK; ++i) {
        err = display_service_session_raw_blit(handle->config.session, &blits[i]);
    }
    return err;
}

/*
 * Narrow the dirty area of a copy to the panel to the pixels that changed. The visible buffer holds the panel
 * image, so this needs a second owned buffer. Rows are scanned from both ends, so a changed row costs little to
 * compare and only unchanged rows, which are then not sent, are read in full.
 */
static bool display_diff_dirty(display_handle_t handle, display_dirty_region_t *changed)
{
    if (handle->panel_frames || handle->visible == NULL || handle->visible == handle->draw) {
        return false;
    }
    int64_t started_us = esp_timer_get_time();
    const size_t bpp = display_bytes_per_pixel(handle->config.pixel_format);
    display_diff_region(&(display_diff_frames_t) {
        .draw = handle->draw,
        .visible = handle->visible,
        .stride = (size_t)handle->config.info.width * bpp,
        .bytes_per_pixel = bpp,
    }, &handle->dirty, changed);
    handle->stats.diff_us = (uint32_t)(esp_timer_get_time() - started_us);
    return true;
}

esp_err_t display_present(display_handle_t handle, bool full, bool *updated)
{
    if (handle == NULL || updated == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!display_is_owner(handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!handle->frame_active) {
        return ESP_ERR_INVALID_STATE;
    }
    *updated = false;
    handle->stats.draw_us = (uint32_t)(esp_timer_get_time() - handle->frame_started_us);
    /* Queued and empty presents return without blocking, so a render loop would otherwise starve the idle task watchdog. */
    if (handle->frame_started_us - handle->yielded_us >= DISPLAY_YIELD_INTERVAL_US) {
        vTaskDelay(1);
        handle->yielded_us = esp_timer_get_time();
    }
    handle->stats.present_us = 0;
    handle->stats.dirty_pixels = 0;
    handle->stats.dirty_rects = 0;
    handle->stats.submitted_bytes = 0;
    handle->stats.diff_us = 0;
    if (!full && !display_dirty_is_valid(&handle->dirty)) {
        handle->frame_active = false;
        return ESP_OK;
    }
    bool submit_full = full || !handle->panel_initialized;
    handle->stats.dirty_pixels = submit_full ? (size_t)handle->config.info.width * handle->config.info.height : display_dirty_total_pixels(&handle->dirty);
    handle->stats.dirty_rects = submit_full ? 1 : handle->dirty.count;
    int64_t start = esp_timer_get_time();
    display_dirty_region_t changed;
    const display_dirty_region_t *sent = &handle->dirty;
    if (!submit_full && display_diff_dirty(handle, &changed)) {
        sent = &changed;
        if (!display_dirty_is_valid(sent)) {
            /* The frame repeats the visible image; keep drawing into the same buffer. */
            handle->stats.present_us = (uint32_t)(esp_timer_get_time() - start);
            handle->frame_active = false;
            return ESP_OK;
        }
    }
    if (handle->panel_frames) {
        esp_err_t err = display_service_session_raw_frame_submit(handle->config.session, handle->draw);
        if (err != ESP_OK) {
            display_invalidate_output(handle);
            ESP_LOGE(TAG, "present failed: %s", esp_err_to_name(err));
            return err;
        }
    } else {
        const display_dirty_rect_t screen = {.width = handle->config.info.width, .height = handle->config.info.height};
        esp_err_t err = submit_full ? display_submit(handle, &screen, 1) : display_submit(handle, sent->rects, sent->count);
        if (err != ESP_OK) {
            /* The failure may belong to the previous queued frame, so resend the whole screen next time. */
            display_invalidate_output(handle);
            handle->stats.submitted_bytes = 0;
            ESP_LOGE(TAG, "present failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    handle->stats.present_us = (uint32_t)(esp_timer_get_time() - start);
    memmove(&handle->history[1], &handle->history[0], sizeof(handle->history[0]) * (DISPLAY_DIRTY_HISTORY - 1));
    handle->history[0] = *sent;
    handle->presented++;
    display_frame_slot_t *slot = display_frame_slot(handle, handle->draw);
    if (slot != NULL) {
        slot->frame = handle->presented;
        slot->known = true;
    }
    handle->panel_initialized = true;
    display_dirty_clear(&handle->dirty);
    handle->frame_active = false;
    handle->visible = handle->draw;
    if (handle->panel_frames) {
        /* A failed lookup leaves draw NULL, so the next begin treats its buffer as unknown. */
        display_service_raw_frame_t next;
        if (display_service_session_raw_frame_acquire(handle->config.session, &next) == ESP_OK) {
            handle->draw = next.pixels;
        } else {
            handle->draw = NULL;
        }
    } else if (handle->config.framebuffer_count == 2) {
        handle->draw = handle->draw == handle->framebuffers[0] ? handle->framebuffers[1] : handle->framebuffers[0];
    }
    *updated = true;
    return ESP_OK;
}

bool display_frame_active(display_handle_t handle)
{
    return display_is_owner(handle) && handle->frame_active;
}

bool display_frame_lost(display_handle_t handle)
{
    return display_is_owner(handle) && handle->frame_active && handle->frame_lost;
}

esp_err_t display_snapshot(display_handle_t handle, const uint8_t **pixels)
{
    if (!pixels) {
        return ESP_ERR_INVALID_ARG;
    }
    *pixels = NULL;
    if (!display_is_owner(handle) || handle->frame_active || !handle->panel_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    *pixels = handle->visible;
    return ESP_OK;
}

canvas2d_handle_t display_canvas(display_handle_t handle)
{
    return display_frame_active(handle) ? handle->canvas : NULL;
}

const display_config_t *display_get_config(display_handle_t handle)
{
    return display_is_owner(handle) ? &handle->config : NULL;
}

const display_stats_t *display_get_stats(display_handle_t handle)
{
    return display_is_owner(handle) ? &handle->stats : NULL;
}
