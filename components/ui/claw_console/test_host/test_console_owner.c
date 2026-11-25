/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_console.h"
#include "esp_console.h"
#include "esp_stdio.h"
#include "claw_task.h"
#include "linenoise/linenoise.h"
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static bool initialized, installed, help;
static bool fail_init, fail_install, fail_register, fail_task, fail_deinit;
static atomic_bool hold_command, command_entered;
static atomic_uint executed, worker_count;
static unsigned initializes, deinitializes, installs, uninstalls;
static ssize_t (*reader)(int, void *, size_t);
static pthread_t worker_thread;
static struct {
    TaskFunction_t fn;
    void *arg;
} worker_data;
static void *run_worker(void *unused)
{
    (void)unused;
    atomic_fetch_add(&worker_count, 1);
    worker_data.fn(worker_data.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *cfg, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    assert(cfg->stack_size == 10240);
    (void)out;
    if (fail_task) {
        return 0;
    }
    worker_data.fn = fn;
    worker_data.arg = arg;
    return pthread_create(&worker_thread, NULL, run_worker, NULL) == 0 ? pdPASS : 0;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    atomic_fetch_sub(&worker_count, 1);
    pthread_exit(NULL);
}

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host";
}

esp_err_t esp_console_init(const esp_console_config_t *cfg)
{
    assert(!initialized && cfg->max_cmdline_length == 512);
    if (fail_init) {
        return ESP_FAIL;
    }
    initialized = true;
    ++initializes;
    return ESP_OK;
}

esp_err_t esp_console_deinit(void)
{
    assert(initialized && !atomic_load(&worker_count));
    if (fail_deinit) {
        return ESP_FAIL;
    }
    initialized = false;
    ++deinitializes;
    return ESP_OK;
}

esp_err_t esp_stdio_install_io_driver(void)
{
    assert(!installed);
    if (fail_install) {
        return ESP_FAIL;
    }
    installed = true;
    ++installs;
    return ESP_OK;
}

void esp_stdio_uninstall_io_driver(void)
{
    assert(installed && !atomic_load(&worker_count));
    installed = false;
    ++uninstalls;
}

esp_err_t esp_console_register_help_command(void)
{
    assert(!help);
    help = true;
    return ESP_OK;
}

esp_err_t esp_console_deregister_help_command(void)
{
    assert(help);
    help = false;
    return ESP_OK;
}

esp_err_t esp_console_run(const char *line, int *result)
{
    assert(installed && initialized && !strcmp(line, "ask"));
    atomic_store(&command_entered, true);
    while (atomic_load(&hold_command)) {
        usleep(1000);
    }
    atomic_fetch_add(&executed, 1);
    *result = 0;
    return ESP_OK;
}

void esp_console_get_completion(const char *line, void *out)
{
    (void)line;
    (void)out;
}

char *esp_console_get_hint(const char *line, int *a, int *b)
{
    (void)line;
    (void)a;
    (void)b;
    return NULL;
}

void linenoiseSetReadFunction(ssize_t (*fn)(int, void *, size_t))
{
    reader = fn;
}

void linenoiseSetDumbMode(int x)
{
    (void)x;
}

int linenoiseProbe(void)
{
    linenoiseSetReadCharacteristics();
    return 0;
}

void linenoiseSetMultiLine(int x)
{
    (void)x;
}

void linenoiseSetCompletionCallback(void (*f)(const char *, void *))
{
    (void)f;
}

void linenoiseSetHintsCallback(linenoiseHintsCallback *f)
{
    (void)f;
}

int linenoiseSetMaxLineLen(size_t size)
{
    assert(size == 512);
    return 0;
}

int linenoiseHistorySetMaxLen(int n)
{
    assert(n == 32);
    return 1;
}

int linenoiseHistoryAdd(const char *line)
{
    (void)line;
    return 1;
}

void linenoiseHistoryFree(void) {}
char *linenoise(const char *prompt)
{
    assert(!strcmp(prompt, "app> "));
    char input;
    return reader(STDIN_FILENO, &input, 1) > 0 ? strdup("ask") : NULL;
}

void linenoiseFree(void *ptr)
{
    free(ptr);
}

static esp_err_t register_commands(void *ctx)
{
    assert(ctx == (void *)1);
    return fail_register ? ESP_FAIL : ESP_OK;
}

static void wait_entered(void)
{
    for (unsigned i = 0; i < 1000 && !atomic_load(&command_entered); ++i) {
        usleep(1000);
    }
    assert(atomic_load(&command_entered));
}

int main(void)
{
    claw_console_config_t config = {.prompt = "app> ", .register_commands = register_commands, .ctx = (void *)1};
    claw_console_handle_t h = NULL, other = NULL;
    const claw_console_config_t unnamed = {.register_commands = register_commands};
    assert(claw_console_create(&unnamed, &h) == ESP_ERR_INVALID_ARG && !h);
    fail_init = true;
    assert(claw_console_create(&config, &h) == ESP_FAIL && !h && !initialized);
    fail_init = false;
    fail_install = true;
    assert(claw_console_create(&config, &h) == ESP_FAIL && !h && !initialized);
    fail_install = false;
    fail_register = true;
    assert(claw_console_create(&config, &h) == ESP_FAIL && !h && !initialized && !installed && !help);
    fail_register = false;
    assert(claw_console_create(&config, &h) == ESP_OK);
    assert(claw_console_create(&config, &other) == ESP_ERR_INVALID_STATE && !other);
    fail_task = true;
    assert(claw_console_start(h) == ESP_ERR_NO_MEM);
    fail_task = false;
    assert(claw_console_delete(h) == ESP_OK);
    // A failed native cleanup must retain an owned handle for a later retry.
    fail_register = fail_deinit = true;
    assert(claw_console_create(&config, &h) == ESP_FAIL && h && initialized && installed);
    fail_register = fail_deinit = false;
    assert(claw_console_delete(h) == ESP_OK);
    int pipes[2];
    assert(pipe(pipes) == 0);
    int original = dup(STDIN_FILENO);
    assert(original >= 0);
    assert(dup2(pipes[0], STDIN_FILENO) >= 0);
    close(pipes[0]);
    int flags = fcntl(STDIN_FILENO, F_GETFL);
    assert(claw_console_create(&config, &h) == ESP_OK);
    assert(claw_console_start(h) == ESP_OK);
    atomic_store(&hold_command, true);
    assert(write(pipes[1], "a", 1) == 1);
    wait_entered();
    assert(claw_console_delete(h) == ESP_ERR_INVALID_STATE);
    assert(claw_console_request_stop(h) == ESP_OK);
    assert(claw_console_join(h, 10) == ESP_ERR_TIMEOUT && installed && initialized);
    assert(write(pipes[1], "b", 1) == 1); // must not execute another command after stop.
    atomic_store(&hold_command, false);
    assert(claw_console_join(h, 2000) == ESP_OK);
    assert(pthread_join(worker_thread, NULL) == 0);
    assert(atomic_load(&executed) == 1);
    assert(claw_console_delete(h) == ESP_OK);
    assert(fcntl(STDIN_FILENO, F_GETFL) == flags);
    char pending;
    assert(read(STDIN_FILENO, &pending, 1) == 1 && pending == 'b');
    // An idle read is also cancelled without deleting the task from outside.
    assert(claw_console_create(&config, &h) == ESP_OK);
    assert(claw_console_start(h) == ESP_OK);
    assert(claw_console_request_stop(h) == ESP_OK);
    assert(claw_console_join(h, 1000) == ESP_OK);
    assert(pthread_join(worker_thread, NULL) == 0);
    assert(claw_console_delete(h) == ESP_OK);
    assert(dup2(original, STDIN_FILENO) >= 0);
    close(original);
    close(pipes[1]);
    assert(initializes == deinitializes && installs == uninstalls && !initialized && !installed && !help);
    puts("PASS: console partial-start rollback, retained cleanup failure, idle cancellation, busy timeout and no new "
         "command after stop");
}
