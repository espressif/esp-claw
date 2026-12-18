/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_service_port.h"

#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

// Linux has no panel: a fixed-size virtual RGB565 display whose pixels are discarded.
#define DISPLAY_SERVICE_LINUX_WIDTH 320
#define DISPLAY_SERVICE_LINUX_HEIGHT 240
#define DISPLAY_SERVICE_LINUX_BITS_PER_PIXEL 16
#define DISPLAY_SERVICE_LINUX_TASK_STACK 8192
// Above the Lua job priority: the linux port can run two busy equal-priority tasks at once on a time slice switch, which races vTaskSuspendAll().
#define DISPLAY_SERVICE_LINUX_TASK_PRIO 6

typedef struct {
    TaskHandle_t task;
    SemaphoreHandle_t stopped;
    uint32_t period_ms;
    volatile bool stop;
} display_service_port_linux_t;

static display_service_port_linux_t s_port;

static void display_service_port_task(void *arg)
{
    (void)arg;
    while (!s_port.stop) {
        uint32_t delay_ms = s_port.period_ms;
        if (display_service_lock() == ESP_OK) {
            uint32_t next_ms = lv_timer_handler();
            display_service_unlock();
            if (next_ms < delay_ms) {
                delay_ms = next_ms;
            }
        }
        TickType_t ticks = pdMS_TO_TICKS(delay_ms);
        vTaskDelay(ticks ? ticks : 1);
    }
    xSemaphoreGive(s_port.stopped);
    vTaskDelete(NULL);
}

void display_service_port_get_info(display_service_info_t *info)
{
    *info = (display_service_info_t) {
        .width = DISPLAY_SERVICE_LINUX_WIDTH, .height = DISPLAY_SERVICE_LINUX_HEIGHT,
        .bits_per_pixel = DISPLAY_SERVICE_LINUX_BITS_PER_PIXEL, .panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_SPI,
    };
}

esp_err_t display_service_port_start(uint32_t task_period_ms)
{
    s_port.stopped = xSemaphoreCreateBinary();
    if (!s_port.stopped) {
        return ESP_ERR_NO_MEM;
    }
    s_port.period_ms = task_period_ms;
    s_port.stop = false;
    if (xTaskCreate(display_service_port_task, "display_service", DISPLAY_SERVICE_LINUX_TASK_STACK, NULL, DISPLAY_SERVICE_LINUX_TASK_PRIO,
                    &s_port.task) != pdPASS) {
        vSemaphoreDelete(s_port.stopped);
        s_port.stopped = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void display_service_port_stop(void)
{
    if (!s_port.task) {
        return;
    }
    s_port.stop = true;
    // The caller does not hold the display lock, so the task exits within one period.
    (void)xSemaphoreTake(s_port.stopped, portMAX_DELAY);
    vSemaphoreDelete(s_port.stopped);
    s_port.stopped = NULL;
    s_port.task = NULL;
}

esp_err_t display_service_port_present(const display_service_raw_blit_t *frame, lv_color_format_t format)
{
    (void)frame;
    (void)format;
    return ESP_OK;
}

uint8_t display_service_port_read_touch(display_service_touch_point_t *points, uint8_t max_points)
{
    (void)points;
    (void)max_points;
    return 0;
}
