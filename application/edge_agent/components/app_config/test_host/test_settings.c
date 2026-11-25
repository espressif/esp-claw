/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_config.h"
#include "claw_im_limits.h"
#include "qq_settings.h"
#include "telegram_settings.h"
#include "claw_service_ref.h"
#include "nvs.h"
#include "claw_task.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void host_fail_next_task(void);
unsigned host_active_tasks(void);
static unsigned applied[16];
static char actual_timezone[32] = "CST-8";
static unsigned fail_apply, inconsistent;
static atomic_bool hold_apply, in_apply;
static void on_inconsistent(const char *id, void *ctx)
{
    (void)id;
    (void)ctx;
    ++inconsistent;
}

static esp_err_t apply(const void *next, const void *previous, void *ctx)
{
    const char *id = ctx;
    (void)previous;
    if (!strcmp(id, "time")) {
        atomic_store(&in_apply, true);
        while (atomic_load(&hold_apply)) {
            vTaskDelay(1);
        }
        strcpy(actual_timezone, ((const time_settings_t *)next)->time_timezone);
        ++applied[0];
        if (fail_apply) {
            --fail_apply;
            return ESP_FAIL;
        }
    } else if (!strcmp(id, "llm")) {
        ++applied[1];
    } else if (!strcmp(id, "web_search")) {
        ++applied[2];
    }
    return ESP_OK;
}

static const char *const components[] = {"wifi", "llm", "im.telegram", "im.qq", "im.feishu", "im.wechat", "web_search",
                                         "http_policy", "scheduler", "time_sync", "mcp_server", "time"
                                        };
// skip names a compiled component whose service is not registered.
static void bind_all(app_config_handle_t handle, const char *skip)
{
    for (size_t i = 0; i < sizeof(components) / sizeof(components[0]); ++i) {
        if (!skip || strcmp(components[i], skip)) {
            assert(app_config_bind(handle, components[i], apply, (void *)components[i]) == ESP_OK);
        }
    }
    assert(app_config_bind(handle, "unknown", apply, NULL) == ESP_ERR_INVALID_ARG);
}

static cJSON *wait_result(app_config_handle_t handle, uint32_t operation)
{
    for (unsigned i = 0; i < 5000; ++i) {
        cJSON *result = NULL;
        assert(app_config_operation_json(handle, operation, &result) == ESP_OK);
        if (cJSON_IsTrue(cJSON_GetObjectItem(result, "done"))) {
            vTaskDelay(2);
            return result;
        }
        cJSON_Delete(result); vTaskDelay(1);
    }
    assert(!"configuration worker failed to finish"); return NULL;
}

static cJSON *run_patch(app_config_handle_t handle, const char *text, bool success)
{
    cJSON *patch = cJSON_Parse(text); assert(patch);
    uint32_t operation;
    assert(app_config_submit(handle, patch, &operation, NULL) == ESP_OK);
    cJSON *result = wait_result(handle, operation);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(result, "ok")) == success);
    return result;
}

static const cJSON *status(const cJSON *root, const char *id)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "_meta"), "providers"))
    if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "id")), id)) {
        return item;
    }
    assert(!"missing provider status"); return NULL;
}

static double number(const cJSON *object, const char *name)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItem(object, name));
}

static void reject(app_config_handle_t handle, const char *text, esp_err_t expected)
{
    unsigned before = host_nvs_writes();
    cJSON *patch = cJSON_Parse(text); assert(patch);
    uint32_t operation;
    const char *message = NULL;
    assert(app_config_submit(handle, patch, &operation, &message) == expected);
    cJSON_Delete(patch);
    if (message) {
        assert(strlen(message) > 0);    // Error text must outlive temporary component patches.
    }
    assert(host_nvs_writes() == before);
}

static app_config_handle_t create(bool ready)
{
    app_config_handle_t handle;
    assert(app_config_create(&(app_config_options_t) {
        .on_inconsistent = on_inconsistent
    }, &handle) == ESP_OK);
    bind_all(handle, NULL);
    assert(app_config_set_runtime_ready(handle, ready) == ESP_OK);
    return handle;
}

int main(void)
{
    settings_store_handle_t legacy, other;
    assert(settings_store_create(&(settings_store_config_t) {"app"}, &legacy) == ESP_OK);
    assert(settings_store_create(&(settings_store_config_t) {"independent"}, &other) == ESP_OK);
    assert(settings_store_set_string(legacy, "cfg_ver", "2") == ESP_OK);
    assert(settings_store_set_string(legacy, "llm_api_key", "legacy-secret") == ESP_OK);
    assert(settings_store_set_string(legacy, "en_channels", "qq") == ESP_OK);
    assert(settings_store_set_string(other, "cfg_ver", "independent") == ESP_OK);
    app_config_handle_t handle = create(true);
    assert(host_active_tasks() == 0);
    char buffer[32];
    assert(settings_store_get_string(other, "cfg_ver", buffer, sizeof(buffer), "") == ESP_OK && !strcmp(buffer, "independent"));
    qq_settings_t qq;
    telegram_settings_t telegram;
    assert(app_config_read(handle, "im.qq", &qq, sizeof(qq)) == ESP_OK && !strcmp(qq.qq_enabled, "true"));
    assert(app_config_read(handle, "im.telegram", &telegram, sizeof(telegram)) == ESP_OK && !strcmp(telegram.telegram_enabled, "false"));
    cJSON *root = NULL;
    assert(app_config_get_json(handle, "llm", NULL, &root) == ESP_OK);
    assert(!cJSON_HasObjectItem(root, "wifi_ssid"));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(root, "llm_api_key")), "********"));
    cJSON_Delete(root);
    // Oversized legacy credentials remain recoverable in their own form; a partial repair cannot erase them.
    char oversized[CLAW_IM_TELEGRAM_TOKEN_BYTES + 1];
    memset(oversized, 'x', sizeof(oversized) - 1); oversized[sizeof(oversized) - 1] = 0;
    assert(settings_store_set_string(legacy, "tg_bot_token", oversized) == ESP_OK);
    assert(app_config_get_json(handle, "im", NULL, &root) == ESP_OK);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(root, "tg_bot_token")), "********"));
    cJSON_Delete(root);
    reject(handle, "{\"telegram_enabled\":\"true\"}", ESP_ERR_NVS_INVALID_LENGTH);
    root = run_patch(handle, "{\"tg_bot_token\":\"\"}", true); cJSON_Delete(root);
    assert(app_config_read(handle, "im.telegram", &telegram, sizeof(telegram)) == ESP_OK);
    assert(!strcmp(telegram.telegram_enabled, "false") && !telegram.tg_bot_token[0]);
    // Invalid legacy channel selection needs an explicit replacement; credentials alone cannot enable it.
    assert(settings_store_set_string(legacy, "en_channels", "qq,typo") == ESP_OK);
    reject(handle, "{\"qq_app_id\":\"example\"}", ESP_ERR_INVALID_ARG);
    root = run_patch(handle, "{\"qq_enabled\":\"false\"}", true); cJSON_Delete(root);
    assert(app_config_read(handle, "im.qq", &qq, sizeof(qq)) == ESP_OK && !strcmp(qq.qq_enabled, "false"));
    assert(settings_store_set_string(legacy, "en_channels", "qq") == ESP_OK);

    reject(handle, "{\"unknown\":\"value\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"llm_timeout_ms\":\"4294967296\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"llm_max_tokens\":\"-1\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"time_timezone\":42}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"time_timezone\":\"UTC0\",\"time_timezone\":\"UTC1\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"wifi_password\":\"short\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"llm_api_key\":\"********\"}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":99}}", ESP_ERR_INVALID_STATE);
    reject(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0.5}}", ESP_ERR_INVALID_ARG);
    reject(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0,\"time\":0}}", ESP_ERR_INVALID_ARG);
    root = run_patch(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0}}", true);
    assert(number(status(root, "time"), "revision") == 1 && number(status(root, "time"), "active_revision") == 1);
    assert(!strcmp(actual_timezone, "UTC0") && applied[0] == 1 && !applied[1] && !applied[2]);
    cJSON_Delete(root);
    reject(handle, "{\"time_timezone\":\"UTC1\",\"_revisions\":{\"time\":0}}", ESP_ERR_INVALID_STATE);
    // An unrelated domain and its credentials never get rewritten.
    assert(settings_store_get_string(legacy, "llm_api_key", buffer, sizeof(buffer), "") == ESP_OK && !strcmp(buffer, "legacy-secret"));
    unsigned calls = applied[0];
    root = run_patch(handle, "{\"time_timezone\":\"UTC0\"}", true); cJSON_Delete(root);
    assert(applied[0] == calls);
    fail_apply = true;
    root = run_patch(handle, "{\"time_timezone\":\"UTC1\"}", false);
    assert(!strcmp(actual_timezone, "UTC0") && number(status(root, "time"), "revision") == 1);
    cJSON_Delete(root);
    host_nvs_fail_commit();
    root = run_patch(handle, "{\"time_timezone\":\"UTC2\"}", false); cJSON_Delete(root);
    time_settings_t time;
    assert(app_config_read(handle, "time", &time, sizeof(time)) == ESP_OK && !strcmp(time.time_timezone, "UTC0"));
    assert(!strcmp(actual_timezone, "UTC0"));
    host_nvs_fail_write("cfg_time");
    root = run_patch(handle, "{\"time_timezone\":\"UTC3\"}", false); cJSON_Delete(root);
    assert(app_config_read(handle, "time", &time, sizeof(time)) == ESP_OK && !strcmp(time.time_timezone, "UTC0"));
    host_fail_next_task();
    reject(handle, "{\"time_timezone\":\"UTC4\"}", ESP_ERR_NO_MEM);
    // Reads stay responsive during an asynchronous native apply; another writer is rejected.
    atomic_store(&hold_apply, true); atomic_store(&in_apply, false);
    cJSON *patch = cJSON_Parse("{\"time_timezone\":\"UTC5\"}"); uint32_t operation;
    assert(app_config_submit(handle, patch, &operation, NULL) == ESP_OK);
    while (!atomic_load(&in_apply)) {
        vTaskDelay(1);
    }
    assert(app_config_get_json(handle, "wifi", NULL, &root) == ESP_OK); cJSON_Delete(root);
    reject(handle, "{\"time_timezone\":\"UTC6\"}", ESP_ERR_INVALID_STATE);
    atomic_store(&hold_apply, false); root = wait_result(handle, operation); cJSON_Delete(root);
    for (unsigned i = 0; i < 20; ++i) {
        char patch_text[96]; snprintf(patch_text, sizeof(patch_text), "{\"time_timezone\":\"UTC%u\"}", i);
        root = run_patch(handle, patch_text, true); cJSON_Delete(root);
    }
    // Repair writes a new record even when the replacement equals the default RAM value.
    assert(settings_store_write_record(legacy, "cfg_time", "{\"version\":1,\"revision\":0,\"values\":{}}") == ESP_OK);
    root = run_patch(handle, "{\"time_timezone\":\"CST-8\"}", true); cJSON_Delete(root);
    assert(app_config_read(handle, "time", &time, sizeof(time)) == ESP_OK && !strcmp(time.time_timezone, "CST-8"));
    fail_apply = 2;
    root = run_patch(handle, "{\"time_timezone\":\"UTC7\"}", false); cJSON_Delete(root);
    assert(inconsistent == 1);
    assert(app_config_read(handle, "time", &time, sizeof(time)) == ESP_OK && !strcmp(time.time_timezone, "CST-8"));
    assert(app_config_delete(handle, 1000) == ESP_OK);
    assert(host_active_tasks() == 0);
    // Failed migration never advances admission; legacy selection and credentials are retained.
    assert(settings_store_set_string(legacy, "cfg_ver", "1") == ESP_OK);
    assert(settings_store_set_string(legacy, "en_cap_groups", "cap_files") == ESP_OK);
    handle = create(false);
    host_nvs_fail_write("cfg_time");
    root = run_patch(handle, "{\"runtime_format\":\"2\",\"time_timezone\":\"UTC8\"}", false); cJSON_Delete(root);
    assert(app_config_get_format(handle, buffer, sizeof(buffer)) == ESP_OK && !strcmp(buffer, "1"));
    root = run_patch(handle, "{\"runtime_format\":\"2\",\"time_timezone\":\"UTC8\"}", true); cJSON_Delete(root);
    assert(app_config_get_format(handle, buffer, sizeof(buffer)) == ESP_OK && !strcmp(buffer, "2"));
    app_config_migration_t *exported = calloc(1, sizeof(*exported)); assert(exported);
    assert(app_config_load_migration(handle, exported) == ESP_OK && exported->enabled_cap_groups_present);
    assert(!strcmp(exported->enabled_cap_groups, "cap_files")); free(exported);
    assert(app_config_delete(handle, 1000) == ESP_OK);
    // A compiled but unregistered module saves its own settings without a false live-success report.
    assert(app_config_create(&(app_config_options_t) {
        0
    }, &handle) == ESP_OK);
    bind_all(handle, "web_search");
    assert(app_config_set_runtime_ready(handle, true) == ESP_OK);
    root = run_patch(handle, "{\"search_provider\":\"brave\"}", true);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(status(root, "web_search"), "state")), "saved"));
    assert(applied[2] == 0); cJSON_Delete(root);
    assert(app_config_delete(handle, 1000) == ESP_OK);
    // Stable references prevent replacement/free while a borrower is active.
    claw_service_ref_handle_t reference;
    int first = 1, second = 2;
    assert(claw_service_ref_create(&reference) == ESP_OK);
    assert(claw_service_ref_set(reference, &first) == ESP_OK);
    assert(claw_service_ref_acquire(reference) == &first);
    assert(claw_service_ref_quiesce(reference, 0) == ESP_ERR_TIMEOUT);
    assert(!claw_service_ref_acquire(reference));
    assert(claw_service_ref_set(reference, &second) == ESP_ERR_INVALID_STATE);
    assert(claw_service_ref_set(reference, &first) == ESP_OK);
    assert(claw_service_ref_acquire(reference) == &first);
    claw_service_ref_release(reference);
    assert(claw_service_ref_quiesce(reference, 0) == ESP_ERR_TIMEOUT);
    claw_service_ref_release(reference);
    assert(claw_service_ref_quiesce(reference, 0) == ESP_OK);
    assert(claw_service_ref_set(reference, &second) == ESP_OK);
    assert(claw_service_ref_acquire(reference) == &second);
    claw_service_ref_release(reference);
    assert(claw_service_ref_delete(reference) == ESP_OK);
    assert(settings_store_delete(legacy) == ESP_OK && settings_store_delete(other) == ESP_OK);
    host_nvs_reset();
    puts("PASS: isolated component records, strict validation, revisions, async reads, apply/storage rollback, migration, task failure and service leases");
}
