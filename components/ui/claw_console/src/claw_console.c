/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_console.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "esp_console.h"
#include "claw_task.h"
#include "esp_stdio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linenoise/linenoise.h"
#define CONSOLE_STACK_BYTES 10240
#define CONSOLE_COMMAND_BYTES 512
#define CONSOLE_POLL_MS 20
#define CONSOLE_START_MS 5000
#define CONSOLE_HISTORY_ITEMS 32
struct claw_console_t {
    const char *prompt, *banner;
    SemaphoreHandle_t ready;
    atomic_bool stopping, running;
    bool initialized, io_installed, help_registered, started, stdin_changed;
    int stdin_flags;
    esp_err_t start_error;
};
static _Atomic(claw_console_handle_t) s_console;
static void pause_read(void)
{
    TickType_t ticks = pdMS_TO_TICKS(CONSOLE_POLL_MS);
    vTaskDelay(ticks ? ticks : 1);
}

static ssize_t read_stoppable(int fd, void *buffer, size_t size)
{
    claw_console_handle_t h = atomic_load(&s_console);
    if (!h) {
        errno = ECANCELED;
        return -1;
    }
    while (!atomic_load(&h->stopping)) {
        ssize_t count = read(fd, buffer, size);
        if (count > 0) {
            return count;
        }
        if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            return count;
        }
        pause_read();
    }
    errno = ECANCELED;
    return -1;
}

// Public weak customization point in IDF linenoise. Keep reads cancellable in
// line editing, cursor probes and history navigation, without SDK task deletion.
void linenoiseSetReadCharacteristics(void)
{
    linenoiseSetReadFunction(read_stoppable);
}

static void worker(void *ctx)
{
    claw_console_handle_t h = ctx;
    h->stdin_flags = fcntl(fileno(stdin), F_GETFL);
    if (h->stdin_flags < 0 || fcntl(fileno(stdin), F_SETFL, h->stdin_flags | O_NONBLOCK) < 0) {
        h->start_error = ESP_FAIL;
        xSemaphoreGive(h->ready);
        atomic_store(&h->running, false);
        claw_task_delete(NULL);
        return;
    }
    h->stdin_changed = true;
    setvbuf(stdin, NULL, _IONBF, 0);
    linenoiseSetReadCharacteristics();
    // The SDK probe reads the nonblocking fd directly with a finite deadline.
    linenoiseSetDumbMode(linenoiseProbe() != 0);
    linenoiseSetReadCharacteristics();
    h->start_error = ESP_OK;
    xSemaphoreGive(h->ready);
    if (h->banner) {
        printf("%s\n", h->banner);
    }
    while (!atomic_load(&h->stopping)) {
        clearerr(stdin);
        char *line = linenoise(h->prompt);
        if (!line) {
            if (!atomic_load(&h->stopping)) {
                pause_read();
            }
            continue;
        }
        if (*line && !atomic_load(&h->stopping)) {
            linenoiseHistoryAdd(line);
            int command_result = 0;
            esp_err_t err = esp_console_run(line, &command_result);
            if (err != ESP_OK) {
                printf("Command failed: %s\n", esp_err_to_name(err));
            } else if (command_result) {
                printf("Command returned %d\n", command_result);
            }
        }
        linenoiseFree(line);
    }
    atomic_store(&h->running, false);
    claw_task_delete(NULL);
}

esp_err_t claw_console_create(const claw_console_config_t *config, claw_console_handle_t *out)
{
    if (!config || !config->prompt || !config->register_commands || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_console_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->prompt = config->prompt;
    h->banner = config->banner;
    atomic_init(&h->stopping, false);
    atomic_init(&h->running, false);
    h->ready = xSemaphoreCreateCounting(1, 0);
    if (!h->ready) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    claw_console_handle_t expected = NULL;
    if (!atomic_compare_exchange_strong(&s_console, &expected, h)) {
        vSemaphoreDelete(h->ready);
        free(h);
        return ESP_ERR_INVALID_STATE;
    }
    esp_console_config_t native = ESP_CONSOLE_CONFIG_DEFAULT();
    native.max_cmdline_length = CONSOLE_COMMAND_BYTES;
    esp_err_t err = esp_console_init(&native);
    if (err == ESP_OK) {
        h->initialized = true;
        err = esp_stdio_install_io_driver();
    }
    if (err == ESP_OK) {
        h->io_installed = true;
        err = esp_console_register_help_command();
    }
    if (err == ESP_OK) {
        h->help_registered = true;
        err = config->register_commands(config->ctx);
    }
    if (err == ESP_OK) {
        linenoiseSetMultiLine(1);
        linenoiseSetCompletionCallback(esp_console_get_completion);
        linenoiseSetHintsCallback((linenoiseHintsCallback *)esp_console_get_hint);
        if (linenoiseSetMaxLineLen(CONSOLE_COMMAND_BYTES) != 0 || !linenoiseHistorySetMaxLen(CONSOLE_HISTORY_ITEMS)) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        esp_err_t cleanup = claw_console_delete(h);
        if (cleanup != ESP_OK) {
            *out = h;
            return cleanup;
        }
        return err;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_console_start(claw_console_handle_t h)
{
    if (!h || !h->initialized || h->started || atomic_load(&h->stopping)) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&h->running, true);
    static const claw_task_config_t task = {.name = "claw_console",
                                            .stack_size = CONSOLE_STACK_BYTES,
                                            .priority = 5,
                                            .core_id = tskNO_AFFINITY,
                                            .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY
                                           };
    if (claw_task_create(&task, worker, h, NULL) != pdPASS) {
        atomic_store(&h->running, false);
        return ESP_ERR_NO_MEM;
    }
    h->started = true;
    if (xSemaphoreTake(h->ready, pdMS_TO_TICKS(CONSOLE_START_MS)) != pdTRUE) {
        atomic_store(&h->stopping, true);
        return ESP_ERR_TIMEOUT;
    }
    return h->start_error;
}

esp_err_t claw_console_request_stop(claw_console_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&h->stopping, true);
    return ESP_OK;
}

esp_err_t claw_console_join(claw_console_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&h->running)) {
        int64_t remaining = deadline - esp_timer_get_time();
        if (remaining <= 0) {
            return ESP_ERR_TIMEOUT;
        }
        uint32_t wait = (remaining + 999) / 1000;
        if (wait > CONSOLE_POLL_MS) {
            wait = CONSOLE_POLL_MS;
        }
        TickType_t ticks = pdMS_TO_TICKS(wait);
        vTaskDelay(ticks ? ticks : 1);
    }
    return ESP_OK;
}

esp_err_t claw_console_delete(claw_console_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (atomic_load(&h->running)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (h->stdin_changed) {
        (void)fcntl(fileno(stdin), F_SETFL, h->stdin_flags);
    }
    // Quiescent callbacks/commands no longer retain application service handles.
    if (h->initialized) {
        if (h->help_registered) {
            esp_err_t err = esp_console_deregister_help_command();
            if (err != ESP_OK) {
                return err;
            }
            h->help_registered = false;
        }
        esp_err_t err = esp_console_deinit();
        if (err != ESP_OK) {
            return err;
        }
        h->initialized = false;
        linenoiseHistoryFree();
    }
    if (h->io_installed) {
        esp_stdio_uninstall_io_driver();
    }
    atomic_store(&s_console, NULL);
    vSemaphoreDelete(h->ready);
    free(h);
    return ESP_OK;
}
