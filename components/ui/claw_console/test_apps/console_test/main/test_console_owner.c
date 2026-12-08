/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "claw_console.h"
#include "claw_paths.h"
#include "claw_task.h"
#include "claw_test_runner.h"
#include "esp_console.h"
#include "esp_stdio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linenoise/linenoise.h"
#include "unity.h"

static bool s_console_active;
static char s_data_root[256];
static char s_file_target[512];
static esp_console_cmd_t s_file_cmd;
static atomic_uint s_file_completed;
static int s_file_result;
static bool s_fail_file_write;
static bool s_fail_commit;

static bool s_initialized;
static bool s_installed;
static bool s_help;
static bool s_fail_init;
static bool s_fail_install;
static bool s_fail_register;
static bool s_fail_task;
static bool s_fail_deinit;
static atomic_bool s_hold_command;
static atomic_bool s_command_entered;
static atomic_uint s_executed;
static atomic_uint s_worker_count;
static unsigned s_initializes;
static unsigned s_deinitializes;
static unsigned s_installs;
static unsigned s_uninstalls;
static ssize_t (*s_reader)(int, void *, size_t);
static SemaphoreHandle_t s_worker_done;
static struct {
    TaskFunction_t fn;
    void *arg;
} s_worker_data;

const char *__real_claw_paths_get(claw_path_root_t root);
esp_err_t __real_claw_paths_join(claw_path_root_t root, const char *subpath, char *out, size_t size);
BaseType_t __real_claw_task_create(const claw_task_config_t *cfg, TaskFunction_t fn, void *arg, TaskHandle_t *out);
void __real_claw_task_delete(TaskHandle_t task);
int64_t __real_esp_timer_get_time(void);
const char *__real_esp_err_to_name(esp_err_t err);

const char *__wrap_claw_paths_get(claw_path_root_t root)
{
    if (!s_console_active) {
        return __real_claw_paths_get(root);
    }
    assert(root == CLAW_PATH_DATA);
    return s_data_root;
}

esp_err_t __wrap_claw_paths_join(claw_path_root_t root, const char *subpath, char *out, size_t size)
{
    if (!s_console_active) {
        return __real_claw_paths_join(root, subpath, out, size);
    }
    assert(root == CLAW_PATH_DATA);
    int length = snprintf(out, size, "%s/%s", s_data_root, subpath);
    return length < 0 || (size_t)length >= size ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

ssize_t __real_write(int fd, const void *data, size_t length);
ssize_t __wrap_write(int fd, const void *data, size_t length)
{
    struct stat st;
    if (s_console_active && s_fail_file_write && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        errno = ENOSPC;
        return -1;
    }
    return __real_write(fd, data, length);
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    if (s_console_active && s_fail_commit && strstr(from, ".cli-tmp")) {
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
}

static void run_worker(void *unused)
{
    (void)unused;
    atomic_fetch_add(&s_worker_count, 1);
    s_worker_data.fn(s_worker_data.arg);
}

BaseType_t __wrap_claw_task_create(const claw_task_config_t *cfg, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    if (!s_console_active) {
        return __real_claw_task_create(cfg, fn, arg, out);
    }
    assert(cfg->stack_size == 10240);
    if (s_fail_task) {
        return 0;
    }
    s_worker_data.fn = fn;
    s_worker_data.arg = arg;
    return __real_claw_task_create(cfg, run_worker, NULL, out);
}

void __wrap_claw_task_delete(TaskHandle_t task)
{
    if (!s_console_active) {
        __real_claw_task_delete(task);
        return;
    }
    assert(!task);
    atomic_fetch_sub(&s_worker_count, 1);
    if (s_worker_done) {
        xSemaphoreGive(s_worker_done);
    }
    __real_claw_task_delete(task);
}

int64_t __wrap_esp_timer_get_time(void)
{
    if (!s_console_active) {
        return __real_esp_timer_get_time();
    }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

const char *__wrap_esp_err_to_name(esp_err_t e)
{
    if (!s_console_active) {
        return __real_esp_err_to_name(e);
    }
    return "host";
}

esp_err_t __wrap_esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    assert(!strcmp(cmd->command, "file"));
    s_file_cmd = *cmd;
    return ESP_OK;
}

esp_err_t __wrap_esp_console_init(const esp_console_config_t *cfg)
{
    assert(!s_initialized && cfg->max_cmdline_length == 512);
    if (s_fail_init) {
        return ESP_FAIL;
    }
    s_initialized = true;
    ++s_initializes;
    return ESP_OK;
}

esp_err_t __wrap_esp_console_deinit(void)
{
    assert(s_initialized && !atomic_load(&s_worker_count));
    if (s_fail_deinit) {
        return ESP_FAIL;
    }
    s_initialized = false;
    ++s_deinitializes;
    return ESP_OK;
}

esp_err_t __wrap_esp_stdio_install_io_driver(void)
{
    assert(!s_installed);
    if (s_fail_install) {
        return ESP_FAIL;
    }
    s_installed = true;
    ++s_installs;
    return ESP_OK;
}

void __wrap_esp_stdio_uninstall_io_driver(void)
{
    assert(s_installed && !atomic_load(&s_worker_count));
    s_installed = false;
    ++s_uninstalls;
}

esp_err_t __wrap_esp_console_register_help_command(void)
{
    assert(!s_help);
    s_help = true;
    return ESP_OK;
}

esp_err_t __wrap_esp_console_deregister_help_command(void)
{
    assert(s_help);
    s_help = false;
    return ESP_OK;
}

esp_err_t __wrap_esp_console_run(const char *line, int *result)
{
    assert(s_installed && s_initialized);
    if (!strcmp(line, "file")) {
        char *argv[] = {"file", "write", s_file_target};
        s_file_result = s_file_cmd.func_w_context(s_file_cmd.context, 3, argv);
        atomic_fetch_add(&s_file_completed, 1);
        *result = s_file_result;
        return ESP_OK;
    }
    assert(!strcmp(line, "ask"));
    atomic_store(&s_command_entered, true);
    while (atomic_load(&s_hold_command)) {
        usleep(1000);
    }
    atomic_fetch_add(&s_executed, 1);
    *result = 0;
    return ESP_OK;
}

void __wrap_esp_console_get_completion(const char *line, linenoiseCompletions *out)
{
    (void)line;
    (void)out;
}

char *__wrap_esp_console_get_hint(const char *line, int *a, int *b)
{
    (void)line;
    (void)a;
    (void)b;
    return NULL;
}

void __wrap_linenoiseSetReadFunction(linenoise_read_bytes_fn fn)
{
    s_reader = fn;
}

void __wrap_linenoiseSetReadCharacteristics(void) {}

void __wrap_linenoiseSetDumbMode(int x)
{
    (void)x;
}

int __wrap_linenoiseProbe(void)
{
    __wrap_linenoiseSetReadCharacteristics();
    return 0;
}

void __wrap_linenoiseSetMultiLine(int x)
{
    (void)x;
}

void __wrap_linenoiseSetCompletionCallback(linenoiseCompletionCallback *f)
{
    (void)f;
}

void __wrap_linenoiseSetHintsCallback(linenoiseHintsCallback *f)
{
    (void)f;
}

int __wrap_linenoiseSetMaxLineLen(size_t size)
{
    assert(size == 512);
    return 0;
}

int __wrap_linenoiseHistorySetMaxLen(int n)
{
    assert(n == 32);
    return 1;
}

int __wrap_linenoiseHistoryAdd(const char *line)
{
    (void)line;
    return 1;
}

void __wrap_linenoiseHistoryFree(void) {}

char *__wrap_linenoise(const char *prompt)
{
    assert(!strcmp(prompt, "app> "));
    char input;
    return s_reader(STDIN_FILENO, &input, 1) > 0 ? strdup(input == 'f' || input == '\n' ? "file" : "ask") : NULL;
}

void __wrap_linenoiseFree(void *ptr)
{
    free(ptr);
}

static esp_err_t register_commands(void *ctx)
{
    assert(ctx == (void *)1);
    return s_fail_register ? ESP_FAIL : ESP_OK;
}

static void wait_entered(void)
{
    for (unsigned i = 0; i < 1000 && !atomic_load(&s_command_entered); ++i) {
        usleep(1000);
    }
    TEST_ASSERT_TRUE(atomic_load(&s_command_entered));
}

static void upload_case(int pipe_fd, const char *target, const char *data, size_t length, int expected)
{
    snprintf(s_file_target, sizeof(s_file_target), "%s", target);
    unsigned before = atomic_load(&s_file_completed);
    TEST_ASSERT_EQUAL((ssize_t)length, write(pipe_fd, data, length));
    for (unsigned i = 0; i < 3000 && atomic_load(&s_file_completed) == before; ++i) {
        usleep(1000);
    }
    TEST_ASSERT_EQUAL_UINT(before + 1, atomic_load(&s_file_completed));
    TEST_ASSERT_EQUAL_INT(expected, s_file_result);
}

static void assert_content(const char *expected, size_t length)
{
    char path[512];
    char actual[8192];
    snprintf(path, sizeof(path), "%s/nested/demo.lua", s_data_root);
    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    size_t got = fread(actual, 1, sizeof(actual), file);
    TEST_ASSERT_FALSE(ferror(file));
    TEST_ASSERT_EQUAL(0, fclose(file));
    file = NULL;
    TEST_ASSERT_EQUAL_UINT(length, got);
    if (length > 0) {
        TEST_ASSERT_EQUAL_MEMORY(expected, actual, length);
    }
}

static void read_case(const char *target, const char *expected, size_t length, int expected_result)
{
    FILE *capture = tmpfile();
    TEST_ASSERT_NOT_NULL(capture);
    TEST_ASSERT_EQUAL(0, fflush(stdout));
    int saved_stdout = dup(STDOUT_FILENO);
    TEST_ASSERT_GREATER_OR_EQUAL(0, saved_stdout);
    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(fileno(capture), STDOUT_FILENO));
    char *argv[] = {"file", "read", (char *)target};
    int result = s_file_cmd.func_w_context(s_file_cmd.context, 3, argv);
    TEST_ASSERT_EQUAL(0, fflush(stdout));
    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(saved_stdout, STDOUT_FILENO));
    TEST_ASSERT_EQUAL(0, close(saved_stdout));
    TEST_ASSERT_EQUAL_INT(expected_result, result);
    rewind(capture);
    char buffer[8192];
    size_t count = fread(buffer, 1, sizeof(buffer), capture);
    TEST_ASSERT_FALSE(ferror(capture));
    TEST_ASSERT_EQUAL(0, fclose(capture));
    capture = NULL;
    if (expected_result == 0) {
        TEST_ASSERT_EQUAL_UINT(length, count);
        if (length > 0) {
            TEST_ASSERT_EQUAL_MEMORY(expected, buffer, length);
        }
    } else {
        TEST_ASSERT_GREATER_THAN(0, (int)count);
    }
}

void claw_test_case_setup(void)
{
    s_console_active = true;
    snprintf(s_data_root, sizeof(s_data_root), "%s", claw_test_runner_root());
    s_file_target[0] = '\0';
    memset(&s_file_cmd, 0, sizeof(s_file_cmd));
    atomic_store(&s_file_completed, 0);
    s_file_result = 0;
    s_fail_file_write = false;
    s_fail_commit = false;
    s_initialized = false;
    s_installed = false;
    s_help = false;
    s_fail_init = false;
    s_fail_install = false;
    s_fail_register = false;
    s_fail_task = false;
    s_fail_deinit = false;
    atomic_store(&s_hold_command, false);
    atomic_store(&s_command_entered, false);
    atomic_store(&s_executed, 0);
    atomic_store(&s_worker_count, 0);
    s_initializes = 0;
    s_deinitializes = 0;
    s_installs = 0;
    s_uninstalls = 0;
    s_reader = NULL;
    s_worker_done = xSemaphoreCreateCounting(8, 0);
    TEST_ASSERT_NOT_NULL(s_worker_done);
}

void claw_test_case_teardown(void)
{
    s_fail_file_write = false;
    s_fail_commit = false;
    s_console_active = false;
    if (s_worker_done) {
        vSemaphoreDelete(s_worker_done);
        s_worker_done = NULL;
    }
}

TEST_CASE("console partial-start rollback, retained cleanup failure, idle cancellation, busy timeout and stop", "[console]")
{
    claw_console_config_t config = {.prompt = "app> ", .register_commands = register_commands, .ctx = (void *)1};
    claw_console_handle_t h = NULL;
    claw_console_handle_t other = NULL;
    const claw_console_config_t unnamed = {.register_commands = register_commands};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_console_create(&unnamed, &h));
    TEST_ASSERT_NULL(h);

    s_fail_init = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_console_create(&config, &h));
    TEST_ASSERT_NULL(h);
    TEST_ASSERT_FALSE(s_initialized);
    s_fail_init = false;

    s_fail_install = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_console_create(&config, &h));
    TEST_ASSERT_NULL(h);
    TEST_ASSERT_FALSE(s_initialized);
    s_fail_install = false;

    s_fail_register = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_console_create(&config, &h));
    TEST_ASSERT_NULL(h);
    TEST_ASSERT_FALSE(s_initialized || s_installed || s_help);
    s_fail_register = false;

    TEST_ASSERT_EQUAL(ESP_OK, claw_console_create(&config, &h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_console_create(&config, &other));
    TEST_ASSERT_NULL(other);

    s_fail_task = true;
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_console_start(h));
    s_fail_task = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_delete(h));
    h = NULL;

    // A failed native cleanup must retain an owned handle for a later retry.
    s_fail_register = s_fail_deinit = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_console_create(&config, &h));
    TEST_ASSERT_NOT_NULL(h);
    TEST_ASSERT_TRUE(s_initialized && s_installed);
    s_fail_register = s_fail_deinit = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_delete(h));
    h = NULL;

    int pipes[2];
    TEST_ASSERT_EQUAL(0, pipe(pipes));
    int original = dup(STDIN_FILENO);
    TEST_ASSERT_GREATER_OR_EQUAL(0, original);
    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(pipes[0], STDIN_FILENO));
    close(pipes[0]);
    int flags = fcntl(STDIN_FILENO, F_GETFL);

    TEST_ASSERT_EQUAL(ESP_OK, claw_console_create(&config, &h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_start(h));
    atomic_store(&s_hold_command, true);
    TEST_ASSERT_EQUAL(1, write(pipes[1], "a", 1));
    wait_entered();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_console_delete(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_request_stop(h));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_console_join(h, 10));
    TEST_ASSERT_TRUE(s_installed && s_initialized);
    TEST_ASSERT_EQUAL(1, write(pipes[1], "b", 1)); // must not execute another command after stop.
    atomic_store(&s_hold_command, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_join(h, 2000));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_worker_done, pdMS_TO_TICKS(2000)));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_executed));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_delete(h));
    h = NULL;
    TEST_ASSERT_EQUAL(flags, fcntl(STDIN_FILENO, F_GETFL));
    char pending;
    TEST_ASSERT_EQUAL(1, read(STDIN_FILENO, &pending, 1));
    TEST_ASSERT_EQUAL('b', pending);

    // An idle read is also cancelled without deleting the task from outside.
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_create(&config, &h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_start(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_request_stop(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_join(h, 1000));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_worker_done, pdMS_TO_TICKS(2000)));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_delete(h));

    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(original, STDIN_FILENO));
    close(original);
    close(pipes[1]);
    TEST_ASSERT_EQUAL_UINT(s_initializes, s_deinitializes);
    TEST_ASSERT_EQUAL_UINT(s_installs, s_uninstalls);
    TEST_ASSERT_FALSE(s_initialized || s_installed || s_help);
}

TEST_CASE("console file streaming, long lines, newline normalization, cancellation, write failure and rollback", "[console]")
{
    claw_console_config_t config = {.prompt = "app> ", .register_commands = register_commands, .ctx = (void *)1};
    claw_console_handle_t h = NULL;
    int pipes[2];
    TEST_ASSERT_EQUAL(0, pipe(pipes));
    int original = dup(STDIN_FILENO);
    TEST_ASSERT_GREATER_OR_EQUAL(0, original);
    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(pipes[0], STDIN_FILENO));
    close(pipes[0]);

    TEST_ASSERT_EQUAL(ESP_OK, claw_console_create(&config, &h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_start(h));

    const char mixed[] = "\r\nfirst\r\nsecond\rthird\n\004";
    upload_case(pipes[1], "nested/demo.lua", mixed, sizeof(mixed) - 1, 0);
    assert_content("first\nsecond\nthird\n", 19);
    read_case("nested/demo.lua", "first\nsecond\nthird\n", 19, 0);

    char long_line[6002];
    memset(long_line, 'x', sizeof(long_line));
    long_line[0] = 'f';
    long_line[sizeof(long_line) - 1] = 4;
    upload_case(pipes[1], "nested/demo.lua", long_line, sizeof(long_line), 0);
    assert_content(long_line + 1, sizeof(long_line) - 2);
    read_case("nested/demo.lua", long_line + 1, sizeof(long_line) - 2, 0);

    char absolute[512];
    snprintf(absolute, sizeof(absolute), "%s/nested/demo.lua", s_data_root);
    read_case(absolute, long_line + 1, sizeof(long_line) - 2, 0);
    read_case("missing.lua", NULL, 0, 1);
    read_case("nested", NULL, 0, 1);
    read_case("../outside", NULL, 0, 1);
    read_case("/system/test.lua", NULL, 0, 1);

    long_line[sizeof(long_line) - 1] = 3;
    upload_case(pipes[1], "nested/demo.lua", long_line, sizeof(long_line), 1);
    assert_content(long_line + 1, sizeof(long_line) - 2);

    long_line[sizeof(long_line) - 1] = 4;
    s_fail_file_write = true;
    upload_case(pipes[1], "nested/demo.lua", long_line, sizeof(long_line), 1);
    s_fail_file_write = false;
    assert_content(long_line + 1, sizeof(long_line) - 2);

    s_fail_commit = true;
    upload_case(pipes[1], "nested/demo.lua", "fchanged\004", 9, 1);
    s_fail_commit = false;
    assert_content(long_line + 1, sizeof(long_line) - 2);

    upload_case(pipes[1], "../outside", "f", 1, 1);
    upload_case(pipes[1], "/system/test.lua", "f", 1, 1);
    upload_case(pipes[1], "nested/demo.lua", "f\004", 2, 0);
    assert_content("", 0);
    upload_case(pipes[1], "nested/demo.lua", "fa\rb\n\n\004", 7, 0);
    assert_content("a\nb\n\n", 5);
    upload_case(pipes[1], "nested/demo.lua", "f\004", 2, 0);
    read_case("nested/demo.lua", "", 0, 0);

    // Console shutdown must interrupt an unfinished paste and preserve the saved file.
    snprintf(s_file_target, sizeof(s_file_target), "nested/demo.lua");
    unsigned before = atomic_load(&s_file_completed);
    TEST_ASSERT_EQUAL(8, write(pipes[1], "fpending", 8));
    usleep(20000);
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_request_stop(h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_join(h, 2000));
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_worker_done, pdMS_TO_TICKS(2000)));
    TEST_ASSERT_EQUAL_UINT(before + 1, atomic_load(&s_file_completed));
    TEST_ASSERT_EQUAL_INT(1, s_file_result);
    assert_content("", 0);
    TEST_ASSERT_EQUAL(ESP_OK, claw_console_delete(h));

    TEST_ASSERT_GREATER_OR_EQUAL(0, dup2(original, STDIN_FILENO));
    close(original);
    close(pipes[1]);
    TEST_ASSERT_EQUAL_UINT(s_initializes, s_deinitializes);
    TEST_ASSERT_EQUAL_UINT(s_installs, s_uninstalls);
    TEST_ASSERT_FALSE(s_initialized || s_installed || s_help);
}
