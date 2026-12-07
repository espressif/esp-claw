/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_console.h"
#include "claw_paths.h"
#include <sys/stat.h>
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
static char data_root[] = "/tmp/console-files-XXXXXX";
static char file_target[512];
static esp_console_cmd_t file_cmd;
static atomic_uint file_completed;
static int file_result;
static bool fail_file_write, fail_commit;

const char *claw_paths_get(claw_path_root_t root)
{
    assert(root == CLAW_PATH_DATA);
    return data_root;
}

esp_err_t claw_paths_join(claw_path_root_t root, const char *subpath, char *out, size_t size)
{
    assert(root == CLAW_PATH_DATA);
    int length = snprintf(out, size, "%s/%s", data_root, subpath);
    return length < 0 || (size_t)length >= size ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

ssize_t __real_write(int fd, const void *data, size_t length);
ssize_t __wrap_write(int fd, const void *data, size_t length)
{
    struct stat st;
    if (fail_file_write && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        errno = ENOSPC;
        return -1;
    }
    return __real_write(fd, data, length);
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    if (fail_commit && strstr(from, ".cli-tmp")) {
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
}

esp_err_t esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    assert(!strcmp(cmd->command, "file"));
    file_cmd = *cmd;
    return ESP_OK;
}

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
    assert(installed && initialized);
    if (!strcmp(line, "file")) {
        char *argv[] = {"file", "write", file_target};
        file_result = file_cmd.func_w_context(file_cmd.context, 3, argv);
        atomic_fetch_add(&file_completed, 1);
        *result = file_result;
        return ESP_OK;
    }
    assert(!strcmp(line, "ask"));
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
    return reader(STDIN_FILENO, &input, 1) > 0 ? strdup(input == 'f' || input == '\n' ? "file" : "ask") : NULL;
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

static void upload_case(int pipe_fd, const char *target, const char *data, size_t length, int expected)
{
    snprintf(file_target, sizeof(file_target), "%s", target);
    unsigned before = atomic_load(&file_completed);
    assert(write(pipe_fd, data, length) == (ssize_t)length);
    for (unsigned i = 0; i < 3000 && atomic_load(&file_completed) == before; ++i) {
        usleep(1000);
    }
    assert(atomic_load(&file_completed) == before + 1 && file_result == expected);
}

static void assert_content(const char *expected, size_t length)
{
    char path[512], actual[8192];
    snprintf(path, sizeof(path), "%s/nested/demo.lua", data_root);
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t got = fread(actual, 1, sizeof(actual), file);
    assert(!ferror(file) && fclose(file) == 0);
    file = NULL;
    assert(got == length && !memcmp(actual, expected, length));
}

static void read_case(const char *target, const char *expected, size_t length, int expected_result)
{
    FILE *capture = tmpfile();
    assert(capture && fflush(stdout) == 0);
    int saved_stdout = dup(STDOUT_FILENO);
    assert(saved_stdout >= 0 && dup2(fileno(capture), STDOUT_FILENO) >= 0);
    char *argv[] = {"file", "read", (char *)target};
    int result = file_cmd.func_w_context(file_cmd.context, 3, argv);
    assert(fflush(stdout) == 0 && dup2(saved_stdout, STDOUT_FILENO) >= 0);
    assert(close(saved_stdout) == 0 && result == expected_result);
    rewind(capture);
    char buffer[8192];
    size_t count = fread(buffer, 1, sizeof(buffer), capture);
    assert(!ferror(capture) && fclose(capture) == 0);
    capture = NULL;
    if (expected_result == 0) {
        assert(count == length && !memcmp(buffer, expected, length));
    } else {
        assert(count > 0);
    }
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
    assert(mkdtemp(data_root));
    assert(claw_console_create(&config, &h) == ESP_OK);
    assert(claw_console_start(h) == ESP_OK);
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
    snprintf(absolute, sizeof(absolute), "%s/nested/demo.lua", data_root);
    read_case(absolute, long_line + 1, sizeof(long_line) - 2, 0);
    read_case("missing.lua", NULL, 0, 1);
    read_case("nested", NULL, 0, 1);
    read_case("../outside", NULL, 0, 1);
    read_case("/system/test.lua", NULL, 0, 1);
    long_line[sizeof(long_line) - 1] = 3;
    upload_case(pipes[1], "nested/demo.lua", long_line, sizeof(long_line), 1);
    assert_content(long_line + 1, sizeof(long_line) - 2);
    long_line[sizeof(long_line) - 1] = 4;
    fail_file_write = true;
    upload_case(pipes[1], "nested/demo.lua", long_line, sizeof(long_line), 1);
    fail_file_write = false;
    assert_content(long_line + 1, sizeof(long_line) - 2);
    fail_commit = true;
    upload_case(pipes[1], "nested/demo.lua", "fchanged\004", 9, 1);
    fail_commit = false;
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
    snprintf(file_target, sizeof(file_target), "nested/demo.lua");
    unsigned before = atomic_load(&file_completed);
    assert(write(pipes[1], "fpending", 8) == 8);
    usleep(20000);
    assert(claw_console_request_stop(h) == ESP_OK);
    assert(claw_console_join(h, 2000) == ESP_OK);
    assert(pthread_join(worker_thread, NULL) == 0);
    assert(atomic_load(&file_completed) == before + 1 && file_result == 1);
    assert_content("", 0);
    assert(claw_console_delete(h) == ESP_OK);
    char cleanup[512];
    snprintf(cleanup, sizeof(cleanup), "%s/nested/demo.lua", data_root);
    assert(unlink(cleanup) == 0);
    snprintf(cleanup, sizeof(cleanup), "%s/nested", data_root);
    assert(rmdir(cleanup) == 0 && rmdir(data_root) == 0);
    assert(dup2(original, STDIN_FILENO) >= 0);
    close(original);
    close(pipes[1]);
    assert(initializes == deinitializes && installs == uninstalls && !initialized && !installed && !help);
    puts("PASS: streaming text, long lines, newline normalization, cancellation, write failure drain and commit rollback");
    puts("PASS: console partial-start rollback, retained cleanup failure, idle cancellation, busy timeout and no new "
         "command after stop");
}
