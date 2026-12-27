/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "scheduler_test.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#include "cJSON.h"
#include "claw_scheduler_internal.h"
#include "claw_test_runner.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "unity.h"

#define SCHEDULER_NVS_NAMESPACE "scheduler"
#define SETTLE_TICKS            5
#define WAIT_TIMEOUT_MS         3000
#define CORRUPT_BYTE            0xff

scheduler_test_fixture_t g_scheduler_test;
static atomic_int_fast64_t s_now_ms;
static atomic_bool s_fail_commit;
static atomic_bool s_fail_rename;
static const char *s_mount_root;

int __wrap_gettimeofday(struct timeval *out, void *zone)
{
    int64_t value = atomic_load(&s_now_ms);
    out->tv_sec = value / 1000;
    out->tv_usec = (value % 1000) * 1000;
    return 0;
}

esp_err_t __real_nvs_commit(nvs_handle_t handle);
esp_err_t __wrap_nvs_commit(nvs_handle_t handle)
{
    return atomic_load(&s_fail_commit) ? ESP_FAIL : __real_nvs_commit(handle);
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    if (atomic_load(&s_fail_rename)) {
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
}

#if CONFIG_IDF_TARGET_LINUX
// During a case the directory test root stands in for the FATFS mount point, whose mkdir() fails with EINVAL.
int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    if (s_mount_root && !strcmp(path, s_mount_root)) {
        errno = EINVAL;
        return -1;
    }
    return __real_mkdir(path, mode);
}
#endif

// Runs on the scheduler task or inside trigger_now(); assert() instead of Unity.
static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    scheduler_test_fixture_t *fixture = ctx;
    snprintf(fixture->pending_id, sizeof(fixture->pending_id), "%s", event->event_id);
    if (atomic_load(&fixture->complete_inline)) {
        assert(claw_scheduler_complete_event(fixture->service, event->event_id, ESP_OK) == ESP_OK);
    }
    cJSON *payload = cJSON_Parse(event->payload_json);
    assert(payload);
    cJSON *id = cJSON_GetObjectItemCaseSensitive(payload, "schedule_id");
    assert(cJSON_IsString(id));
    assert(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(payload, "planned_time_ms")));
    claw_scheduler_snapshot_t snapshot;
    assert(claw_scheduler_get_snapshot(fixture->service, id->valuestring, &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_RUNNING);
    assert(claw_scheduler_pause(fixture->service, id->valuestring) == ESP_ERR_INVALID_STATE);
    assert(claw_scheduler_reload(fixture->service) == ESP_ERR_INVALID_STATE);
    cJSON_Delete(payload);
    atomic_fetch_add(&fixture->publications, 1);
    while (atomic_load(&fixture->block_publish)) {
        vTaskDelay(1);
    }
    return atomic_load(&fixture->publish_result);
}

static esp_err_t clear_state(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SCHEDULER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_all(handle);
    if (err == ESP_OK) {
        err = __real_nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static void join(char *out, const char *root, const char *name)
{
    TEST_ASSERT(snprintf(out, SCHEDULER_TEST_PATH_BYTES, "%s/%s", root, name) < SCHEDULER_TEST_PATH_BYTES);
}

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    memset(&g_scheduler_test, 0, sizeof(g_scheduler_test));
    atomic_store(&s_now_ms, SCHEDULER_TEST_EPOCH_MS);
    atomic_store(&s_fail_commit, false);
    atomic_store(&s_fail_rename, false);
    TEST_ASSERT_EQUAL(0, setenv("TZ", "UTC0", 1));
    tzset();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_erase());
        err = nvs_flash_init();
    }
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(ESP_OK, clear_state());
    join(g_scheduler_test.path, root, "schedules.json");
    join(g_scheduler_test.backup, root, "schedules.json.bak");
    join(g_scheduler_test.corrupt, root, "schedules.json.corrupt");
    join(g_scheduler_test.results, root, "results");
    claw_scheduler_config_t config = CLAW_SCHEDULER_DEFAULT_CONFIG();
    config.schedules_path = g_scheduler_test.path;
    config.tick_ms = SCHEDULER_TEST_TICK_MS;
    config.publish_event = publish;
    config.publish_ctx = &g_scheduler_test;
    config.persist_after_fire = true;
    g_scheduler_test.config = config;
    s_mount_root = root;
}

void claw_test_case_teardown(void)
{
    s_mount_root = NULL;
    atomic_store(&g_scheduler_test.block_publish, false);
    atomic_store(&s_fail_commit, false);
    atomic_store(&s_fail_rename, false);
    // Run every step even after a failure; Lua jobs must stop before the scheduler they reference goes away.
    esp_err_t err = ESP_OK;
    if (g_scheduler_test.runtime) {
        esp_err_t stop = claw_lua_runtime_stop(g_scheduler_test.runtime, SCHEDULER_TEST_LUA_STOP_MS);
        esp_err_t del = claw_lua_runtime_delete(g_scheduler_test.runtime);
        err = stop != ESP_OK ? stop : del;
        g_scheduler_test.runtime = NULL;
    }
    if (g_scheduler_test.reference) {
        esp_err_t quiesce = claw_service_ref_quiesce(g_scheduler_test.reference, SCHEDULER_TEST_LUA_STOP_MS);
        esp_err_t del = claw_service_ref_delete(g_scheduler_test.reference);
        err = err != ESP_OK ? err : quiesce != ESP_OK ? quiesce : del;
        g_scheduler_test.reference = NULL;
    }
    if (g_scheduler_test.service) {
        esp_err_t stop = claw_scheduler_stop(g_scheduler_test.service, SCHEDULER_TEST_STOP_MS);
        esp_err_t del = claw_scheduler_delete(g_scheduler_test.service);
        err = err != ESP_OK ? err : stop != ESP_OK ? stop : del;
        g_scheduler_test.service = NULL;
    }
    esp_err_t clear = clear_state();
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(ESP_OK, clear);
}

void scheduler_test_advance_ms(int64_t delta_ms)
{
    atomic_fetch_add(&s_now_ms, delta_ms);
}

void scheduler_test_settle(void)
{
    vTaskDelay(pdMS_TO_TICKS(SETTLE_TICKS * SCHEDULER_TEST_TICK_MS) + SETTLE_TICKS);
}

void scheduler_test_wait_publications(unsigned expected)
{
    const int64_t start = esp_timer_get_time();
    while (atomic_load(&g_scheduler_test.publications) < expected && esp_timer_get_time() - start < WAIT_TIMEOUT_MS * 1000LL) {
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL(expected, atomic_load(&g_scheduler_test.publications));
}

void scheduler_test_fail_commit(bool fail)
{
    atomic_store(&s_fail_commit, fail);
}

void scheduler_test_fail_rename(bool fail)
{
    atomic_store(&s_fail_rename, fail);
}

void scheduler_test_corrupt_state(void)
{
    nvs_handle_t handle;
    TEST_ASSERT_EQUAL(ESP_OK, nvs_open(SCHEDULER_NVS_NAMESPACE, NVS_READWRITE, &handle));
    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, SCHEDULER_NVS_NAMESPACE, NVS_TYPE_BLOB, &it);
    unsigned corrupted = 0;
    while (err == ESP_OK) {
        nvs_entry_info_t info;
        TEST_ASSERT_EQUAL(ESP_OK, nvs_entry_info(it, &info));
        size_t size = 0;
        TEST_ASSERT_EQUAL(ESP_OK, nvs_get_blob(handle, info.key, NULL, &size));
        uint8_t *garbage = malloc(size);
        TEST_ASSERT_NOT_NULL(garbage);
        memset(garbage, CORRUPT_BYTE, size);
        err = nvs_set_blob(handle, info.key, garbage, size);
        free(garbage);
        TEST_ASSERT_EQUAL(ESP_OK, err);
        ++corrupted;
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    TEST_ASSERT_EQUAL(ESP_OK, __real_nvs_commit(handle));
    nvs_close(handle);
    TEST_ASSERT_GREATER_THAN_UINT(0, corrupted);
}

void scheduler_test_put_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t written = fwrite(text, 1, strlen(text), f);
    TEST_ASSERT_EQUAL(0, fclose(f));
    TEST_ASSERT_EQUAL(strlen(text), written);
}

void scheduler_test_parse(const char *json, claw_scheduler_item_t *item)
{
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, claw_scheduler_parse_item_json_string(json, item), json);
}

void scheduler_test_create(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_create(&g_scheduler_test.config, &g_scheduler_test.service));
}

void scheduler_test_delete(void)
{
    claw_scheduler_handle_t service = g_scheduler_test.service;
    g_scheduler_test.service = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_delete(service));
}
