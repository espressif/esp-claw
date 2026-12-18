/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_console.h"
#include "claw_console_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>
#include <unistd.h>
#include "claw_task.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_stdio.h"
#include "esp_vfs_eventfd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linenoise/linenoise.h"
#if CONFIG_ESP_CONSOLE_UART
#include "driver/uart_vfs.h"
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "hal/usb_serial_jtag_ll.h"
#elif CONFIG_ESP_CONSOLE_USB_CDC
#include "esp_vfs_cdcacm.h"
#endif

#define CONSOLE_STACK_BYTES 10240
#define CONSOLE_COMMAND_BYTES 512
#define CONSOLE_HISTORY_ITEMS 32
#define CONSOLE_TASK_PRIORITY 5
#define CONSOLE_EOF_DELAY_MS 10

struct claw_console_t {
    const char *prompt;
    const char *banner;
    StaticSemaphore_t exited_buf;
    SemaphoreHandle_t exited;
    atomic_bool stopping;
    atomic_bool running;
    bool initialized;
    bool io_installed;
    bool help_registered;
    bool started;
    bool stdin_changed;
    int stdin_flags;
    int stop_fd;
    unsigned char last_input;
};

static _Atomic(claw_console_handle_t) s_console;

static ssize_t read_input(claw_console_handle_t h, int fd, void *buffer, size_t size)
{
    if (!h) {
        errno = ECANCELED;
        return -1;
    }
    while (!atomic_load(&h->stopping)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int max_fd = fd;
        if (h->stop_fd >= 0) {
            FD_SET(h->stop_fd, &rfds);
            if (h->stop_fd > max_fd) {
                max_fd = h->stop_fd;
            }
        }
#if CONFIG_IDF_TARGET_LINUX
        /* FreeRTOS linux port cannot block in host syscalls without starving lower-priority tasks. */
        struct timeval tv = {0, 0};
        int ready = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (ready == 0) {
            vTaskDelay(1);
            continue;
        }
#else
        int ready = select(max_fd + 1, &rfds, NULL, NULL, NULL);
#endif
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (atomic_load(&h->stopping) || (h->stop_fd >= 0 && FD_ISSET(h->stop_fd, &rfds))) {
            break;
        }
        if (FD_ISSET(fd, &rfds)) {
            ssize_t count = read(fd, buffer, size);
            if (count > 0) {
                h->last_input = ((const unsigned char *)buffer)[count - 1];
                return count;
            }
            if (count == 0) {
                return 0;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                continue;
            }
            return -1;
        }
    }
    errno = ECANCELED;
    return -1;
}

ssize_t claw_console_read_raw(claw_console_handle_t handle, void *buffer, size_t size)
{
    return read_input(handle, STDIN_FILENO, buffer, size);
}

unsigned char claw_console_last_input(claw_console_handle_t handle)
{
    return handle ? handle->last_input : 0;
}

bool claw_console_is_stopping(claw_console_handle_t handle)
{
    return !handle || atomic_load(&handle->stopping);
}

static ssize_t read_stoppable(int fd, void *buffer, size_t size)
{
    ssize_t count = read_input(atomic_load(&s_console), fd, buffer, size);
    // Linenoise expects LF; retain raw CR in last_input for the file receiver's CRLF handling.
    for (ssize_t i = 0; i < count; ++i) {
        if (((char *)buffer)[i] == '\r') {
            ((char *)buffer)[i] = '\n';
        }
    }
    return count;
}

// Public weak customization point in IDF linenoise. Keep reads cancellable across line editing and probes.
void linenoiseSetReadCharacteristics(void)
{
    linenoiseSetReadFunction(read_stoppable);
}

static esp_err_t console_io_install(void)
{
    fflush(stdout);
    (void)fsync(fileno(stdout));
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    if (!usb_serial_jtag_is_driver_installed()) {
        /* Clear stale USB-Serial/JTAG interrupt enables (e.g. SOF left enabled across resets) before installing the driver ISR. */
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    }
#endif
    esp_err_t err = esp_stdio_install_io_driver();
    if (err != ESP_OK) {
        return err;
    }
    // esp_stdio defaults to CR-to-LF conversion, which loses CRLF boundaries.
#if CONFIG_ESP_CONSOLE_UART
    if (uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_LF) != 0) {
        esp_stdio_uninstall_io_driver();
        return ESP_FAIL;
    }
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
#elif CONFIG_ESP_CONSOLE_USB_CDC
    esp_vfs_dev_cdcacm_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
#endif
    return ESP_OK;
}

static void console_io_uninstall(void)
{
    fflush(stdout);
    (void)fsync(fileno(stdout));
    esp_stdio_uninstall_io_driver();
}

static void worker(void *ctx)
{
    claw_console_handle_t h = ctx;
    if (h->banner) {
        printf("%s\n", h->banner);
    }
    while (!atomic_load(&h->stopping)) {
        clearerr(stdin);
        char *line = linenoise(h->prompt);
        if (!line) {
            if (!atomic_load(&h->stopping)) {
                TickType_t ticks = pdMS_TO_TICKS(CONSOLE_EOF_DELAY_MS);
                vTaskDelay(ticks ? ticks : 1);
            }
            continue;
        }
        if (*line && !atomic_load(&h->stopping)) {
            linenoiseHistoryAdd(line);
            int command_result = 0;
            esp_err_t err = esp_console_run(line, &command_result);
            if (err == ESP_ERR_NOT_FOUND) {
                puts("Unrecognized command");
            } else if (err == ESP_ERR_INVALID_ARG) {
                // Ignore whitespace-only lines.
            } else if (err != ESP_OK) {
                printf("Command failed: %s\n", esp_err_to_name(err));
            } else if (command_result != 0) {
                printf("Command returned %d\n", command_result);
            }
        }
        linenoiseFree(line);
    }
    atomic_store(&h->running, false);
    xSemaphoreGive(h->exited);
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
    h->stop_fd = -1;
    h->exited = xSemaphoreCreateBinaryStatic(&h->exited_buf);
    atomic_init(&h->stopping, false);
    atomic_init(&h->running, false);
    if (!h->exited) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    claw_console_handle_t expected = NULL;
    if (!atomic_compare_exchange_strong(&s_console, &expected, h)) {
        vSemaphoreDelete(h->exited);
        free(h);
        return ESP_ERR_INVALID_STATE;
    }

    esp_vfs_eventfd_config_t eventfd_cfg = ESP_VFS_EVENTD_CONFIG_DEFAULT();
    esp_err_t err = esp_vfs_eventfd_register(&eventfd_cfg);
    if (err == ESP_ERR_INVALID_STATE) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        h->stop_fd = eventfd(0, 0);
        if (h->stop_fd < 0) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        esp_console_config_t native = ESP_CONSOLE_CONFIG_DEFAULT();
        native.max_cmdline_length = CONSOLE_COMMAND_BYTES;
#if CONFIG_LOG_COLORS
        native.hint_color = atoi(LOG_COLOR_CYAN);
#else
        native.hint_color = -1;
#endif
        err = esp_console_init(&native);
    }
    if (err == ESP_OK) {
        h->initialized = true;
        err = console_io_install();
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
        h->stdin_flags = fcntl(STDIN_FILENO, F_GETFL);
        if (h->stdin_flags < 0 || fcntl(STDIN_FILENO, F_SETFL, h->stdin_flags | O_NONBLOCK) < 0) {
            err = ESP_FAIL;
        } else {
            h->stdin_changed = true;
            setvbuf(stdin, NULL, _IONBF, 0);
        }
    }
    if (err == ESP_OK) {
        linenoiseSetMultiLine(1);
        linenoiseSetCompletionCallback(esp_console_get_completion);
        linenoiseSetHintsCallback((linenoiseHintsCallback *)esp_console_get_hint);
        linenoiseAllowEmpty(false);
        if (linenoiseSetMaxLineLen(CONSOLE_COMMAND_BYTES) != 0 || !linenoiseHistorySetMaxLen(CONSOLE_HISTORY_ITEMS)) {
            err = ESP_ERR_NO_MEM;
        } else {
            linenoiseSetDumbMode(linenoiseProbe() != 0);
            linenoiseSetReadFunction(read_stoppable);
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
    static const claw_task_config_t task = {
        .name = "claw_console",
        .stack_size = CONSOLE_STACK_BYTES,
        .priority = CONSOLE_TASK_PRIORITY,
        .core_id = tskNO_AFFINITY,
        .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY,
    };
    if (claw_task_create(&task, worker, h, NULL) != pdPASS) {
        atomic_store(&h->running, false);
        return ESP_ERR_NO_MEM;
    }
    h->started = true;
    return ESP_OK;
}

esp_err_t claw_console_request_stop(claw_console_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_exchange(&h->stopping, true) && h->stop_fd >= 0) {
        uint64_t signal = 1;
        ssize_t written = write(h->stop_fd, &signal, sizeof(signal));
        if (written != (ssize_t)sizeof(signal) && errno != EAGAIN && errno != EWOULDBLOCK) {
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t claw_console_join(claw_console_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load(&h->running)) {
        return ESP_OK;
    }
    TickType_t ticks = 0;
    if (timeout_ms > 0) {
        ticks = pdMS_TO_TICKS(timeout_ms);
        if (ticks == 0) {
            ticks = 1;
        }
    }
    if (xSemaphoreTake(h->exited, ticks) == pdTRUE) {
        xSemaphoreGive(h->exited);
        return ESP_OK;
    }
    return atomic_load(&h->running) ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t claw_console_delete(claw_console_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (atomic_load(&h->running)) {
        return ESP_ERR_INVALID_STATE;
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
    if (h->stdin_changed) {
        (void)fcntl(STDIN_FILENO, F_SETFL, h->stdin_flags);
        h->stdin_changed = false;
    }
    if (h->io_installed) {
        console_io_uninstall();
        h->io_installed = false;
    }
    if (h->stop_fd >= 0) {
        close(h->stop_fd);
        h->stop_fd = -1;
    }
    atomic_store(&s_console, NULL);
    vSemaphoreDelete(h->exited);
    free(h);
    return ESP_OK;
}
