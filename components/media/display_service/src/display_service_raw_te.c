/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "display_service_raw_te.h"

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "display_raw_te";

#define RAW_TE_MIN_PERIOD_US      12000
#define RAW_TE_MAX_PERIOD_US      25000
#define RAW_TE_TIMEOUT_US         100000
/* Measured vertical blanking for CO5300 is ~540 us; bound active scan from both sides. */
#define RAW_TE_MIN_BLANK_US       400
#define RAW_TE_MAX_BLANK_US       750
#define RAW_TE_SCAN_GUARD_US      350
/* Lower and upper throughput bounds for 40 MHz QSPI staged blits (~16.8 B/us measured, 20 B/us wire). */
#define RAW_TE_MIN_BYTES_PER_US   16
#define RAW_TE_MAX_BYTES_PER_US   20
#define RAW_TE_COMMAND_BUDGET_US  250
#define RAW_TE_VBLANK_WINDOW_US   250
#define RAW_TE_CHASE_WINDOW_US    1500
#define RAW_TE_TICK_US            ((int64_t)portTICK_PERIOD_MS * 1000LL)
#define RAW_TE_INTR_HELPER_STACK  3072

typedef struct {
    int64_t edge_us;
    int64_t period_us;
} raw_te_sample_t;

struct display_service_raw_te {
    pcnt_unit_handle_t unit;
    pcnt_channel_handle_t channel;
    SemaphoreHandle_t edge_ready;
    portMUX_TYPE lock;
    raw_te_sample_t sample; /* Shared with ISR under lock. */
    raw_te_sample_t frame;  /* Owned by RAW presenter under dummy_mutex. */
    int height;
    size_t row_bytes;
    bool enabled;
    bool started;
};

static bool IRAM_ATTR raw_te_on_edge(pcnt_unit_handle_t unit, const pcnt_watch_event_data_t *event, void *arg)
{
    (void)unit;
    (void)event;
    display_service_raw_te_t te = arg;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&te->lock);
    const int64_t period = now - te->sample.edge_us;
    te->sample.period_us = period >= RAW_TE_MIN_PERIOD_US && period <= RAW_TE_MAX_PERIOD_US ? period : 0;
    te->sample.edge_us = now;
    portEXIT_CRITICAL_ISR(&te->lock);
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(te->edge_ready, &wake);
    return wake == pdTRUE;
}

#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
typedef struct {
    display_service_raw_te_t te;
    const pcnt_event_callbacks_t *callbacks;
    SemaphoreHandle_t done;
    esp_err_t err;
} raw_te_intr_reg_ctx_t;

static void raw_te_register_intr_task(void *arg)
{
    raw_te_intr_reg_ctx_t *ctx = arg;
    SemaphoreHandle_t done = ctx->done;
    ctx->err = pcnt_unit_register_event_callbacks(ctx->te->unit, ctx->callbacks, ctx->te);
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

static esp_err_t raw_te_register_callbacks_on_core(display_service_raw_te_t te,
                                                   const pcnt_event_callbacks_t *callbacks,
                                                   BaseType_t core_id)
{
    raw_te_intr_reg_ctx_t ctx = {
        .te = te,
        .callbacks = callbacks,
        .done = xSemaphoreCreateBinary(),
        .err = ESP_FAIL,
    };
    if (ctx.done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const BaseType_t created = xTaskCreatePinnedToCore(raw_te_register_intr_task, "raw_te_intr",
                                                       RAW_TE_INTR_HELPER_STACK, &ctx,
                                                       uxTaskPriorityGet(NULL), NULL, core_id);
    if (created != pdPASS) {
        vSemaphoreDelete(ctx.done);
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(ctx.done, portMAX_DELAY);
    vSemaphoreDelete(ctx.done);
    return ctx.err;
}
#endif

static esp_err_t raw_te_register_callbacks(display_service_raw_te_t te, const pcnt_event_callbacks_t *callbacks)
{
    esp_err_t ret = pcnt_unit_register_event_callbacks(te->unit, callbacks, te);
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    if (ret != ESP_OK) {
        /* PCNT binds a shared interrupt group to a single CPU core; try each pinned core in case the caller migrated. */
        for (BaseType_t core = 0; core < CONFIG_FREERTOS_NUMBER_OF_CORES; ++core) {
            ret = raw_te_register_callbacks_on_core(te, callbacks, core);
            if (ret == ESP_OK) {
                break;
            }
        }
    }
#endif
    return ret;
}

esp_err_t display_service_raw_te_create(int gpio, int height, size_t row_bytes, display_service_raw_te_t *out)
{
    ESP_RETURN_ON_FALSE(out != NULL && gpio >= 0 && height > 0 && row_bytes > 0, ESP_ERR_INVALID_ARG, TAG, "invalid TE arguments");
    *out = NULL;
    esp_err_t ret;
    display_service_raw_te_t te = heap_caps_calloc(1, sizeof(*te), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(te != NULL, ESP_ERR_NO_MEM, TAG, "allocate RAW TE state");
    te->lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    te->height = height;
    te->row_bytes = row_bytes;
    te->edge_ready = xSemaphoreCreateBinary();
    ESP_GOTO_ON_FALSE(te->edge_ready != NULL, ESP_ERR_NO_MEM, fail, TAG, "allocate RAW TE semaphore");

    /* Route the panel's TE output through the GPIO matrix to PCNT once; RAW sessions only start/stop it. */
    const pcnt_unit_config_t unit = {.low_limit = -1, .high_limit = 1};
    const pcnt_chan_config_t channel = {.edge_gpio_num = gpio, .level_gpio_num = -1};
    const pcnt_event_callbacks_t callbacks = {.on_reach = raw_te_on_edge};
    ESP_GOTO_ON_ERROR(pcnt_new_unit(&unit, &te->unit), fail, TAG, "create TE counter");
    ESP_GOTO_ON_ERROR(pcnt_new_channel(te->unit, &channel, &te->channel), fail, TAG, "connect TE input");
    ESP_GOTO_ON_ERROR(gpio_set_pull_mode(gpio, GPIO_PULLUP_ONLY), fail, TAG, "configure TE input pull-up");
    ESP_GOTO_ON_ERROR(pcnt_channel_set_edge_action(te->channel, PCNT_CHANNEL_EDGE_ACTION_HOLD,
                                                   PCNT_CHANNEL_EDGE_ACTION_INCREASE), fail, TAG, "select TE falling edge");
    ESP_GOTO_ON_ERROR(pcnt_unit_add_watch_point(te->unit, unit.high_limit), fail, TAG, "watch TE edges");
    ESP_GOTO_ON_ERROR(raw_te_register_callbacks(te, &callbacks), fail, TAG, "register TE callback");
    *out = te;
    ESP_LOGI(TAG, "RAW scan synchronization ready on GPIO%d", gpio);
    return ESP_OK;

fail:
    display_service_raw_te_delete(te);
    return ret;
}

esp_err_t display_service_raw_te_start(display_service_raw_te_t te)
{
    ESP_RETURN_ON_FALSE(te != NULL, ESP_ERR_INVALID_ARG, TAG, "RAW TE handle missing");
    if (te->started) {
        return ESP_OK;
    }
    esp_err_t ret = ESP_OK;
    portENTER_CRITICAL(&te->lock);
    te->sample = (raw_te_sample_t) {
        0
    };
    portEXIT_CRITICAL(&te->lock);
    te->frame = (raw_te_sample_t) {
        0
    };
    (void)xSemaphoreTake(te->edge_ready, 0);

    if (!te->enabled) {
        ESP_GOTO_ON_ERROR(pcnt_unit_enable(te->unit), fail, TAG, "enable TE counter");
        te->enabled = true;
    }
    ESP_GOTO_ON_ERROR(pcnt_unit_clear_count(te->unit), fail, TAG, "clear TE counter");
    ESP_GOTO_ON_ERROR(pcnt_unit_start(te->unit), fail, TAG, "start TE counter");
    te->started = true;
    return ESP_OK;

fail:
    display_service_raw_te_stop(te);
    return ret;
}

void display_service_raw_te_stop(display_service_raw_te_t te)
{
    if (te == NULL) {
        return;
    }
    if (te->started) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(pcnt_unit_stop(te->unit));
        te->started = false;
    }
    if (te->enabled) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(pcnt_unit_disable(te->unit));
        te->enabled = false;
    }
}

void display_service_raw_te_delete(display_service_raw_te_t te)
{
    if (te == NULL) {
        return;
    }
    display_service_raw_te_stop(te);
    if (te->channel) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(pcnt_del_channel(te->channel));
        te->channel = NULL;
    }
    if (te->unit) {
        esp_err_t err = pcnt_del_unit(te->unit);
        if (err != ESP_OK) {
            /* An interrupt may still reference the callback context. */
            ESP_LOGE(TAG, "delete TE counter failed: %s", esp_err_to_name(err));
            return;
        }
        te->unit = NULL;
    }
    if (te->edge_ready) {
        vSemaphoreDelete(te->edge_ready);
        te->edge_ready = NULL;
    }
    heap_caps_free(te);
}

void display_service_raw_te_begin_frame(display_service_raw_te_t te)
{
    if (te == NULL) {
        return;
    }
    te->frame = (raw_te_sample_t) {
        0
    };
}

static int64_t raw_te_tx_max_us(size_t bytes)
{
    if (bytes == 0) {
        return 0;
    }
    const size_t tx_us = bytes / RAW_TE_MIN_BYTES_PER_US + (bytes % RAW_TE_MIN_BYTES_PER_US != 0 ? 1 : 0);
    return (int64_t)tx_us + RAW_TE_COMMAND_BUDGET_US;
}

static void raw_te_delay_us(int64_t wait_us)
{
    if (wait_us <= 0) {
        return;
    }
    if (wait_us >= 2 * RAW_TE_TICK_US) {
        TickType_t ticks = (TickType_t)((wait_us - RAW_TE_TICK_US) / RAW_TE_TICK_US);
        vTaskDelay(ticks > 0 ? ticks : 1);
    } else {
        esp_rom_delay_us((uint32_t)wait_us);
    }
}

esp_err_t display_service_raw_te_wait(display_service_raw_te_t te, int y_start, int y_end, size_t bytes)
{
    ESP_RETURN_ON_FALSE(te != NULL && y_start >= 0 && y_end > y_start && y_end <= te->height,
                        ESP_ERR_INVALID_ARG, TAG, "invalid RAW TE arguments");
    const bool starts_frame = (te->frame.edge_us == 0);
    const int64_t tx_max = raw_te_tx_max_us(bytes);
    const int64_t tx_min = (int64_t)(bytes / RAW_TE_MAX_BYTES_PER_US);
    /* Reserve worst-case time for any subsequent scan-ordered blits below y_end in the same frame. */
    const int64_t tail_tx_max = (starts_frame && y_end < te->height) ?
                                raw_te_tx_max_us((size_t)(te->height - y_end) * te->row_bytes) : 0;
    const int64_t timeout = esp_timer_get_time() + RAW_TE_TIMEOUT_US;
    while (esp_timer_get_time() < timeout) {
        portENTER_CRITICAL(&te->lock);
        raw_te_sample_t sample = te->sample;
        portEXIT_CRITICAL(&te->lock);
        const int64_t now = esp_timer_get_time();
        if (sample.period_us != 0 && now - sample.edge_us < RAW_TE_MAX_PERIOD_US) {
            if (!starts_frame && now - te->frame.edge_us >= 2 * RAW_TE_MAX_PERIOD_US) {
                te->frame = sample;
            }
            const raw_te_sample_t ref = starts_frame ? sample : te->frame;
            const int64_t period = ref.period_us;
            const int64_t scan_max_us = period - RAW_TE_MIN_BLANK_US;
            const int64_t scan_min_us = period - RAW_TE_MAX_BLANK_US;
            /* Keep [y_start, y_end) writes after the current scan and ahead of the next scan at both endpoints. */
            const int64_t earliest_top = y_start == 0 ? ref.edge_us :
                                         ref.edge_us + (int64_t)y_start * scan_max_us / te->height + RAW_TE_SCAN_GUARD_US;
            const int64_t earliest_bot = ref.edge_us + (int64_t)y_end * scan_max_us / te->height + RAW_TE_SCAN_GUARD_US - tx_min;
            int64_t earliest = earliest_top > earliest_bot ? earliest_top : earliest_bot;

            const int64_t latest_top = ref.edge_us + period + (int64_t)y_start * scan_min_us / te->height - RAW_TE_SCAN_GUARD_US;
            const int64_t latest_bot = ref.edge_us + period + (int64_t)y_end * scan_min_us / te->height - RAW_TE_SCAN_GUARD_US - tx_max;
            int64_t latest = latest_top < latest_bot ? latest_top : latest_bot;
            if (latest < earliest) {
                const int64_t rect_scan_us = (int64_t)(y_end - y_start) * scan_min_us / te->height;
                if (tx_max <= rect_scan_us) {
                    earliest = (earliest + latest) / 2;
                    latest = earliest + RAW_TE_VBLANK_WINDOW_US;
                } else {
                    latest = earliest + RAW_TE_CHASE_WINDOW_US;
                }
            }
            if (tail_tx_max > 0) {
                int64_t tail_latest = ref.edge_us + period + scan_min_us - RAW_TE_SCAN_GUARD_US - tx_max - tail_tx_max;
                if (tail_latest < earliest + RAW_TE_CHASE_WINDOW_US) {
                    tail_latest = earliest + RAW_TE_CHASE_WINDOW_US;
                }
                if (tail_latest < latest) {
                    latest = tail_latest;
                }
            }
            if (now < earliest) {
                raw_te_delay_us(earliest - now);
                continue;
            }
            if (now <= latest) {
                if (starts_frame) {
                    te->frame = ref;
                }
                return ESP_OK;
            }
            if (!starts_frame && sample.edge_us > te->frame.edge_us) {
                te->frame = sample;
                continue;
            }
        }
        (void)xSemaphoreTake(te->edge_ready, pdMS_TO_TICKS(RAW_TE_MAX_PERIOD_US / 1000));
    }
    ESP_LOGW(TAG, "timed out waiting for a RAW scan window");
    return ESP_ERR_TIMEOUT;
}
