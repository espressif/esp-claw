/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_test_ui.h"
#include "audio_hub.h"
#include <stdlib.h>
#include <string.h>

#include <stdatomic.h>
#include <stddef.h>
#include "dev_display_lcd.h"
#include "display_service.h"
#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define UI_RESOURCE_SAMPLE_CALLS 16

static const char *TAG = "audio_test_ui";
static const char *const s_devices[] = {
    ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, ESP_BOARD_DEVICE_NAME_LCD_TOUCH, ESP_BOARD_DEVICE_NAME_LCD_BRIGHTNESS,
};

/* Linker wrappers have no context; only the Unity fixture changes these handles. */
static struct {
    size_t opened;
    dev_display_lcd_handles_t *lcd;
    uint32_t bytes_per_pixel;
    SemaphoreHandle_t stack_lock;
    TaskStatus_t *task_snapshot;
    audio_test_stack_stats_t *stack_records;
    size_t stack_count;
    _Atomic uint32_t calls;
    _Atomic uint32_t bytes;
    _Atomic uint32_t errors;
    _Atomic uint32_t internal_min;
    _Atomic uint32_t psram_min;
    _Atomic uint32_t tasks_peak;
    _Atomic uint32_t internal_largest_min;
    _Atomic uint32_t psram_largest_min;
    _Atomic uint32_t app_tracks_peak;
    _Atomic uint32_t stack_sample_errors;
    _Atomic uint32_t first_ms;
    _Atomic uint32_t last_ms;
    _Atomic bool fail_next_color;
} s_fixture;

void audio_test_ui_fail_next_color(void)
{
    atomic_store(&s_fixture.fail_next_color, true);
}

esp_err_t __real_esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io, int command, const void *color, size_t bytes);

esp_err_t __wrap_esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io, int command, const void *color, size_t bytes)
{
    if (atomic_exchange(&s_fixture.fail_next_color, false)) {
        return ESP_ERR_NO_MEM;
    }
    return __real_esp_lcd_panel_io_tx_color(io, command, color, bytes);
}

static void sample_min(_Atomic uint32_t *minimum, uint32_t value)
{
    uint32_t previous = atomic_load(minimum);
    while (value < previous && !atomic_compare_exchange_weak(minimum, &previous, value)) {
    }
}

static void sample_max(_Atomic uint32_t *maximum, uint32_t value)
{
    uint32_t previous = atomic_load(maximum);
    while (value > previous && !atomic_compare_exchange_weak(maximum, &previous, value)) {}
}

static void sample_stacks(void)
{
#if CONFIG_AUDIO_TEST_STACK_STATS
    if (!s_fixture.stack_lock || xSemaphoreTake(s_fixture.stack_lock, 0) != pdTRUE) {
        return;
    }
    UBaseType_t count = uxTaskGetSystemState(s_fixture.task_snapshot, AUDIO_TEST_UI_MAX_TASKS, NULL);
    if (!count) {
        atomic_fetch_add(&s_fixture.stack_sample_errors, 1);
    }
    for (UBaseType_t i = 0; i < count; ++i) {
        const TaskStatus_t *task = &s_fixture.task_snapshot[i];
        size_t slot = 0;
        while (slot < s_fixture.stack_count && s_fixture.stack_records[slot].task_id != task->xTaskNumber) {
            ++slot;
        }
        if (slot == s_fixture.stack_count) {
            if (slot == AUDIO_TEST_UI_MAX_TASKS) {
                atomic_fetch_add(&s_fixture.stack_sample_errors, 1);
                continue;
            }
            s_fixture.stack_count++;
            s_fixture.stack_records[slot] = (audio_test_stack_stats_t) {
                .task_id = task->xTaskNumber, .minimum_free_bytes = UINT32_MAX
            };
        }
        /* Names borrow TCB storage; keep only copied values after the snapshot returns. */
        audio_test_stack_stats_t *entry = &s_fixture.stack_records[slot];
        entry->priority = task->uxCurrentPriority;
        uint32_t free_bytes = task->usStackHighWaterMark * sizeof(StackType_t);
        if (free_bytes < entry->minimum_free_bytes) {
            entry->minimum_free_bytes = free_bytes;
        }
    }
    xSemaphoreGive(s_fixture.stack_lock);
#endif
}

esp_err_t __real_esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start, int y_start, int x_end, int y_end, const void *pixels);

esp_err_t __wrap_esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start, int y_start, int x_end, int y_end, const void *pixels)
{
    esp_err_t err = __real_esp_lcd_panel_draw_bitmap(panel, x_start, y_start, x_end, y_end, pixels);
    if (s_fixture.lcd && panel == s_fixture.lcd->panel_handle) {
        if (err == ESP_OK && x_end > x_start && y_end > y_start) {
            uint32_t calls = atomic_fetch_add(&s_fixture.calls, 1) + 1;
            atomic_fetch_add(&s_fixture.bytes, (uint32_t)(x_end - x_start) * (uint32_t)(y_end - y_start) * s_fixture.bytes_per_pixel);
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
            uint32_t empty = 0;
            atomic_compare_exchange_strong(&s_fixture.first_ms, &empty, now);
            atomic_store(&s_fixture.last_ms, now);
            if (calls == 1 || calls % UI_RESOURCE_SAMPLE_CALLS == 0) {
                sample_min(&s_fixture.internal_min, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
                sample_min(&s_fixture.psram_min, heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                sample_min(&s_fixture.internal_largest_min, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
                sample_min(&s_fixture.psram_largest_min, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                sample_max(&s_fixture.tasks_peak, uxTaskGetNumberOfTasks());
                audio_mixer_handle_t mixer = NULL; size_t total = 0, used = 0;
                if (audio_hub_get_mixer(&mixer) == ESP_OK && audio_mixer_get_app_track_usage(mixer, &total, &used) == ESP_OK) {
                    sample_max(&s_fixture.app_tracks_peak, used);
                }
                sample_stacks();
            }
        } else if (err != ESP_OK) {
            atomic_fetch_add(&s_fixture.errors, 1);
        }
    }
    return err;
}

void audio_test_ui_destroy(void)
{
    display_service_stop();
    while (s_fixture.opened) {
        esp_err_t err = esp_board_manager_deinit_device_by_name(s_devices[s_fixture.opened - 1]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Device cleanup failed: %s", esp_err_to_name(err));
            break;
        }
        s_fixture.opened--;
    }
    s_fixture.lcd = NULL;
    if (s_fixture.stack_lock) {
        vSemaphoreDelete(s_fixture.stack_lock);
        s_fixture.stack_lock = NULL;
    }
    free(s_fixture.task_snapshot); s_fixture.task_snapshot = NULL;
    s_fixture.stack_records = NULL; s_fixture.stack_count = 0;
}

esp_err_t audio_test_ui_create(void)
{
    if (s_fixture.opened) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_fixture.calls, 0);
    atomic_store(&s_fixture.fail_next_color, false);
    atomic_store(&s_fixture.bytes, 0);
    atomic_store(&s_fixture.errors, 0);
    atomic_store(&s_fixture.internal_min, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    atomic_store(&s_fixture.psram_min, heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    atomic_store(&s_fixture.tasks_peak, uxTaskGetNumberOfTasks());
    atomic_store(&s_fixture.first_ms, 0);
    atomic_store(&s_fixture.last_ms, 0);
    atomic_store(&s_fixture.internal_largest_min, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    atomic_store(&s_fixture.psram_largest_min, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    atomic_store(&s_fixture.app_tracks_peak, 0); atomic_store(&s_fixture.stack_sample_errors, 0);
    esp_err_t err = ESP_OK;
#if CONFIG_AUDIO_TEST_STACK_STATS
    size_t snapshot_bytes = AUDIO_TEST_UI_MAX_TASKS * sizeof(TaskStatus_t);
    size_t bytes = snapshot_bytes + AUDIO_TEST_UI_MAX_TASKS * sizeof(audio_test_stack_stats_t);
    s_fixture.task_snapshot = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fixture.task_snapshot) {
        s_fixture.task_snapshot = malloc(bytes);
    }
    s_fixture.stack_lock = xSemaphoreCreateMutex();
    if (!s_fixture.task_snapshot || !s_fixture.stack_lock) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    s_fixture.stack_records = (void *)((uint8_t *)s_fixture.task_snapshot + snapshot_bytes);
    s_fixture.stack_count = 0;
#endif
    for (size_t i = 0; i < sizeof(s_devices) / sizeof(s_devices[0]); ++i) {
        err = esp_board_manager_init_device_by_name(s_devices[i]);
        if (err != ESP_OK) {
            goto fail;
        }
        s_fixture.opened++;
    }
    dev_display_lcd_config_t *config = NULL;
    err = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, (void **)&s_fixture.lcd);
    if (err == ESP_OK) {
        err = esp_board_manager_get_device_config(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, (void **)&config);
    }
    if (err == ESP_OK && (!s_fixture.lcd || !s_fixture.lcd->panel_handle || !config || !config->bits_per_pixel)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        goto fail;
    }
    s_fixture.bytes_per_pixel = (config->bits_per_pixel + 7) / 8;
    return ESP_OK;
fail:
    audio_test_ui_destroy();
    return err;
}

void audio_test_ui_stats(audio_test_ui_stats_t *out)
{
    if (!out) {
        return;
    }
    *out = (audio_test_ui_stats_t) {
        .calls = atomic_load(&s_fixture.calls), .bytes = atomic_load(&s_fixture.bytes), .errors = atomic_load(&s_fixture.errors),
        .internal_min = atomic_load(&s_fixture.internal_min), .psram_min = atomic_load(&s_fixture.psram_min),
        .internal_largest_min = atomic_load(&s_fixture.internal_largest_min), .psram_largest_min = atomic_load(&s_fixture.psram_largest_min),
        .app_tracks_peak = atomic_load(&s_fixture.app_tracks_peak), .stack_sample_errors = atomic_load(&s_fixture.stack_sample_errors),
        .tasks_peak = atomic_load(&s_fixture.tasks_peak), .first_ms = atomic_load(&s_fixture.first_ms), .last_ms = atomic_load(&s_fixture.last_ms),
    };
}

size_t audio_test_ui_copy_stacks(audio_test_stack_stats_t *out, size_t capacity)
{
    if (!out || !capacity || !s_fixture.stack_lock) {
        return 0;
    }
    xSemaphoreTake(s_fixture.stack_lock, portMAX_DELAY);
    size_t count = s_fixture.stack_count < capacity ? s_fixture.stack_count : capacity;
    memcpy(out, s_fixture.stack_records, count * sizeof(*out));
    xSemaphoreGive(s_fixture.stack_lock);
    return count;
}
