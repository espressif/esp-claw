/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "sdkconfig.h"
#include "unity.h"
#include "claw_test_fs.h"
#include "claw_test_runner.h"

// Set to any value on linux to run every case once and exit with the failure status instead of serving the menu.
#define CLAW_TEST_RUN_ALL_ENV "CLAW_TEST_RUN_ALL"

static const char *TAG = "claw_test_runner";
static const char *s_root;

#if CONFIG_IDF_TARGET_LINUX
#include <sched.h>

/*
 * The FreeRTOS linux port cannot pause a switched-out task thread, so on several host CPUs two busy tasks run in
 * parallel and race kernel state such as uxSchedulerSuspended. Pin the process before any task thread starts.
 */
__attribute__((constructor)) static void claw_test_pin_to_one_cpu(void)
{
    int cpu = sched_getcpu();
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu < 0 ? 0 : cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        perror("claw_test_runner: sched_setaffinity");
    }
}
#endif

const char *claw_test_runner_root(void)
{
    return s_root;
}

static esp_err_t remove_children(const char *dir)
{
    DIR *handle = opendir(dir);
    if (!handle) {
        return ESP_FAIL;
    }
    esp_err_t err = ESP_OK;
    struct dirent *entry;
    while (err == ESP_OK && (entry = readdir(handle)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        char *path = NULL;
        if (asprintf(&path, "%s/%s", dir, entry->d_name) < 0) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            err = ESP_FAIL;
        } else if (S_ISDIR(st.st_mode)) {
            err = remove_children(path);
            if (err == ESP_OK && rmdir(path) != 0) {
                err = ESP_FAIL;
            }
        } else if (unlink(path) != 0) {
            err = ESP_FAIL;
        }
        if (err == ESP_FAIL) {
            ESP_LOGE(TAG, "Cannot remove %s: errno %d", path, errno);
        }
        free(path);
    }
    closedir(handle);
    return err;
}

__attribute__((weak)) void claw_test_case_setup(void)
{
}

__attribute__((weak)) void claw_test_case_teardown(void)
{
}

void setUp(void)
{
    // A case that crashed mid-write can leave entries FATFS cannot remove; the test partition is disposable.
    esp_err_t err = remove_children(s_root);
    if (err == ESP_FAIL && claw_test_fs_format() == ESP_OK) {
        err = remove_children(s_root);
    }
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, err, "failed to empty the test root");
    claw_test_case_setup();
}

void tearDown(void)
{
    claw_test_case_teardown();
}

void app_main(void)
{
    esp_err_t err = claw_test_fs_mount(&s_root);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "test root unavailable: %s", esp_err_to_name(err));
        abort();
    }
#if CONFIG_IDF_TARGET_LINUX
    if (getenv(CLAW_TEST_RUN_ALL_ENV)) {
        UNITY_BEGIN();
        unity_run_all_tests();
        exit(UNITY_END() ? EXIT_FAILURE : EXIT_SUCCESS);
    }
#endif
    unity_run_menu();
}
