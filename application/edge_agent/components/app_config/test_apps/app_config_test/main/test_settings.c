/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "claw_im_limits.h"
#include "claw_service_ref.h"
#include "claw_task.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "llm_settings.h"
#include "sdkconfig.h"
#include "telegram_settings.h"
#include "test_mocks.h"
#include "unity.h"

static unsigned s_applied[16];
static char s_actual_timezone[32] = "CST-8";
static unsigned s_fail_apply;
static unsigned s_inconsistent;
static atomic_bool s_hold_apply;
static atomic_bool s_in_apply;

static void on_inconsistent(const char *id, void *ctx)
{
    (void)id;
    (void)ctx;
    ++s_inconsistent;
}

static esp_err_t apply(const void *next, const void *previous, void *ctx)
{
    const char *id = ctx;
    (void)previous;
    if (strcmp(id, "time") == 0) {
        atomic_store(&s_in_apply, true);
        while (atomic_load(&s_hold_apply)) {
            vTaskDelay(1);
        }
        snprintf(s_actual_timezone, sizeof(s_actual_timezone), "%s", ((const time_settings_t *)next)->time_timezone);
        ++s_applied[0];
        if (s_fail_apply) {
            --s_fail_apply;
            return ESP_FAIL;
        }
    } else if (strcmp(id, "llm") == 0) {
        ++s_applied[1];
    } else if (strcmp(id, "web_search") == 0) {
        ++s_applied[2];
    }
    return ESP_OK;
}

static const char *const s_components[] = {
    "wifi", "llm", "image_gen", "im.telegram", "im.qq", "im.feishu", "im.wechat", "web_search",
    "http_policy", "scheduler", "time_sync", "mcp_server", "skills_lab", "time"
};

static void bind_all(app_config_handle_t handle, const char *skip)
{
    for (size_t i = 0; i < sizeof(s_components) / sizeof(s_components[0]); ++i) {
        if (!skip || strcmp(s_components[i], skip) != 0) {
            const app_config_ops_t ops = {.apply = apply};
            TEST_ASSERT_EQUAL(ESP_OK, app_config_bind(handle, s_components[i], &ops, (void *)s_components[i]));
        }
    }
    const app_config_ops_t ops = {.apply = apply};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_bind(handle, "unknown", &ops, NULL));
}

static cJSON *wait_result(app_config_handle_t handle, uint32_t operation)
{
    for (unsigned i = 0; i < 5000; ++i) {
        cJSON *result = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, app_config_operation_json(handle, operation, &result));
        if (cJSON_IsTrue(cJSON_GetObjectItem(result, "done"))) {
            vTaskDelay(2);
            return result;
        }
        cJSON_Delete(result);
        vTaskDelay(1);
    }
    TEST_FAIL_MESSAGE("configuration worker failed to finish");
    return NULL;
}

static cJSON *run_patch(app_config_handle_t handle, const char *text, bool success)
{
    cJSON *patch = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(patch);
    uint32_t operation = 0;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_submit(handle, patch, &operation, NULL));
    cJSON *result = wait_result(handle, operation);
    TEST_ASSERT_EQUAL(success, cJSON_IsTrue(cJSON_GetObjectItem(result, "ok")));
    return result;
}

static const cJSON *provider_status(const cJSON *root, const char *id)
{
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "_meta"), "providers")) {
        if (strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "id")), id) == 0) {
            return item;
        }
    }
    TEST_FAIL_MESSAGE("missing provider status");
    return NULL;
}

static double number_field(const cJSON *object, const char *name)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItem(object, name));
}

static void reject_patch(app_config_handle_t handle, const char *text, esp_err_t expected)
{
    unsigned before = mock_nvs_writes();
    cJSON *patch = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(patch);
    uint32_t operation = 0;
    const char *message = NULL;
    TEST_ASSERT_EQUAL(expected, app_config_submit(handle, patch, &operation, &message));
    cJSON_Delete(patch);
    if (message) {
        TEST_ASSERT_GREATER_THAN(0U, (unsigned)strlen(message));
    }
    TEST_ASSERT_EQUAL_UINT(before, mock_nvs_writes());
}

static void wait_tasks_drained(void)
{
    for (unsigned i = 0; i < 100 && mock_active_tasks() > 0; ++i) {
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL_UINT(0, mock_active_tasks());
}

static app_config_handle_t create_config(bool ready)
{
    app_config_handle_t handle = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_create(&(app_config_options_t) {
        .on_inconsistent = on_inconsistent
    }, &handle));
    bind_all(handle, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_runtime_ready(handle, ready));
    return handle;
}

void claw_test_case_setup(void)
{
    memset(s_applied, 0, sizeof(s_applied));
    snprintf(s_actual_timezone, sizeof(s_actual_timezone), "CST-8");
    s_fail_apply = 0;
    s_inconsistent = 0;
    atomic_store(&s_hold_apply, false);
    atomic_store(&s_in_apply, false);
    mock_nvs_reset();
    mock_nvs_set_active(true);
    mock_task_set_active(true);
}

void claw_test_case_teardown(void)
{
    atomic_store(&s_hold_apply, false);
    mock_task_set_active(false);
    mock_nvs_set_active(false);
    mock_nvs_reset();
}

typedef struct {
    app_config_handle_t owner;
    unsigned prepares;
    unsigned commits;
    unsigned aborts;
    bool fail_prepare;
    bool fail_finish;
    wifi_settings_t observed;
} tx_fixture_t;

typedef struct {
    tx_fixture_t *fixture;
    wifi_settings_t next;
} tx_handle_t;

static esp_err_t tx_prepare(const void *next, const void *previous, void **out, void *ctx)
{
    (void)previous;
    tx_fixture_t *fixture = ctx;
    fixture->prepares++;
    if (fixture->fail_prepare) {
        return ESP_ERR_TIMEOUT;
    }
    tx_handle_t *tx = calloc(1, sizeof(*tx));
    if (!tx) {
        return ESP_ERR_NO_MEM;
    }
    tx->fixture = fixture;
    tx->next = *(const wifi_settings_t *)next;
    *out = tx;
    return ESP_OK;
}

static esp_err_t tx_finish(void *handle, bool committed, const void *next, const void *previous, void *ctx)
{
    (void)next;
    (void)previous;
    (void)ctx;
    tx_handle_t *tx = handle;
    tx_fixture_t *fixture = tx->fixture;
    if (committed) {
        fixture->commits++;
        if (fixture->fail_finish) {
            free(tx);
            return ESP_FAIL;
        }
        (void)app_config_read(fixture->owner, "wifi", &fixture->observed, sizeof(fixture->observed));
    } else {
        fixture->aborts++;
    }
    free(tx);
    return ESP_OK;
}

static const app_config_ops_t s_tx_ops = {
    .prepare = tx_prepare,
    .finish = tx_finish,
};

TEST_CASE("Two-phase prepare/finish persists before commit, aborts on NVS error, and restores on finish error", "[app_config]")
{
    tx_fixture_t fixture = {.owner = create_config(true)};
    app_config_handle_t handle = fixture.owner;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_bind(handle, "wifi", &(app_config_ops_t) {
        0
    }, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_bind(handle, "wifi", &s_tx_ops, &fixture));
    const char *first = "{\"wifi_ssid\":\"first\",\"wifi_password\":\"first-password\"}";

    fixture.fail_prepare = true;
    cJSON_Delete(run_patch(handle, first, false));
    TEST_ASSERT_EQUAL_UINT(1, fixture.prepares);
    TEST_ASSERT_EQUAL_UINT(0, fixture.commits);
    TEST_ASSERT_EQUAL_UINT(0, fixture.aborts);

    fixture.fail_prepare = false;
    mock_nvs_fail_commit();
    cJSON_Delete(run_patch(handle, first, false));
    TEST_ASSERT_EQUAL_UINT(1, fixture.aborts);
    TEST_ASSERT_EQUAL_UINT(0, fixture.commits);

    cJSON *root = run_patch(handle, first, true);
    TEST_ASSERT_EQUAL_UINT(1, fixture.commits);
    // Readers stay on the previous revision while finish() is still running.
    TEST_ASSERT_EQUAL_STRING("", fixture.observed.wifi_ssid);
    wifi_settings_t after = {0};
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "wifi", &after, sizeof(after)));
    TEST_ASSERT_EQUAL_STRING("first", after.wifi_ssid);
    TEST_ASSERT_EQUAL(1, number_field(provider_status(root, "wifi"), "revision"));
    TEST_ASSERT_EQUAL(1, number_field(provider_status(root, "wifi"), "active_revision"));
    cJSON_Delete(root);

    fixture.fail_finish = true;
    cJSON_Delete(run_patch(handle, "{\"wifi_ssid\":\"other\",\"wifi_password\":\"other-password\"}", false));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_json(handle, "wifi", NULL, &root));
    TEST_ASSERT_EQUAL_STRING("first", cJSON_GetStringValue(cJSON_GetObjectItem(root, "wifi_ssid")));
    TEST_ASSERT_EQUAL_STRING("********", cJSON_GetStringValue(cJSON_GetObjectItem(root, "wifi_password")));
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));
}

TEST_CASE("Device credentials default only on first use and cannot mix with static endpoints", "[app_config]")
{
    app_config_handle_t handle = create_config(true);
    llm_settings_t llm;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "llm", &llm, sizeof(llm)));
    TEST_ASSERT_TRUE(llm_settings_is_trial(&llm));
    TEST_ASSERT_EQUAL_STRING("device-chat", llm.llm_model);
    TEST_ASSERT_EQUAL(ESP_OK, settings_schema_validate(&llm_settings_schema, &llm, NULL));
    reject_patch(handle, "{\"llm_api_key\":\"user-key\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"llm_base_url\":\"https://example.invalid\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"llm_endpoint_provider\":\"static\"}", ESP_ERR_INVALID_ARG);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));

    settings_store_handle_t store = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_create(&(settings_store_config_t) {"app"}, &store));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_write_record(store, "cfg_llm",
                                                          "{\"version\":1,\"revision\":7,\"values\":{\"llm_model\":\"existing\",\"llm_api_key\":\"user-key\","
                                                          "\"llm_backend_type\":\"openai_compatible\",\"llm_base_url\":\"https://example.invalid\"}}"));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_delete(store));
    handle = create_config(true);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "llm", &llm, sizeof(llm)));
    TEST_ASSERT_EQUAL_STRING("static", llm.llm_endpoint_provider);
    TEST_ASSERT_EQUAL_STRING("existing", llm.llm_model);
    TEST_ASSERT_EQUAL_STRING("user-key", llm.llm_api_key);
    TEST_ASSERT_EQUAL(ESP_OK, settings_schema_validate(&llm_settings_schema, &llm, NULL));
    cJSON_Delete(run_patch(handle, "{\"llm_endpoint_provider\":\"trial\",\"llm_model\":\"device-chat\","
                           "\"llm_base_url\":\"\",\"llm_api_key\":\"\"}", true));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "llm", &llm, sizeof(llm)));
    TEST_ASSERT_TRUE(llm_settings_is_trial(&llm));
    TEST_ASSERT_EQUAL_STRING("", llm.llm_api_key);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));
}

TEST_CASE("app_config manages isolated records, validation, revisions, rollback, repair and task failure", "[app_config]")
{
    settings_store_handle_t store = NULL;
    settings_store_handle_t other = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_create(&(settings_store_config_t) {"app"}, &store));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_create(&(settings_store_config_t) {"independent"}, &other));
    // Obsolete per-field keys are neither read nor erased.
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_set_string(store, "llm_api_key", "stale-secret"));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_set_string(store, "en_channels", "qq"));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_set_string(other, "marker", "independent"));

    app_config_handle_t handle = create_config(true);
    wait_tasks_drained();

    char buffer[32];
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_get_string(other, "marker", buffer, sizeof(buffer), ""));
    TEST_ASSERT_EQUAL_STRING("independent", buffer);

    telegram_settings_t telegram;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "im.telegram", &telegram, sizeof(telegram)));
    TEST_ASSERT_EQUAL_STRING("true", telegram.telegram_enabled);

    cJSON *root = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_json(handle, "llm", NULL, &root));
    TEST_ASSERT_FALSE(cJSON_HasObjectItem(root, "wifi_ssid"));
    TEST_ASSERT_EQUAL_STRING("", cJSON_GetStringValue(cJSON_GetObjectItem(root, "llm_api_key")));
    cJSON_Delete(root);

    // A corrupt record stays visible as failed; only a complete replacement repairs it.
    char *corrupt = malloc(CLAW_IM_TELEGRAM_TOKEN_BYTES + 96);
    TEST_ASSERT_NOT_NULL(corrupt);
    int length = snprintf(corrupt, CLAW_IM_TELEGRAM_TOKEN_BYTES + 96, "{\"version\":1,\"revision\":1,\"values\":{\"tg_bot_token\":\"");
    memset(corrupt + length, 'x', CLAW_IM_TELEGRAM_TOKEN_BYTES);
    strcpy(corrupt + length + CLAW_IM_TELEGRAM_TOKEN_BYTES, "\"}}");
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_write_record(store, "cfg_telegram", corrupt));
    free(corrupt);
    corrupt = NULL;

    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_json(handle, "im", NULL, &root));
    TEST_ASSERT_EQUAL_STRING("failed", cJSON_GetStringValue(cJSON_GetObjectItem(provider_status(root, "im.telegram"), "state")));
    cJSON_Delete(root);

    reject_patch(handle, "{\"telegram_enabled\":\"false\"}", ESP_ERR_INVALID_SIZE);
    root = run_patch(handle, "{\"tg_bot_token\":\"\",\"telegram_enabled\":\"false\"}", true);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "im.telegram", &telegram, sizeof(telegram)));
    TEST_ASSERT_EQUAL_STRING("false", telegram.telegram_enabled);
    TEST_ASSERT_EQUAL('\0', telegram.tg_bot_token[0]);

    reject_patch(handle, "{\"unknown\":\"value\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"llm_timeout_ms\":\"4294967296\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"llm_max_tokens\":\"-1\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"time_timezone\":42}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"time_timezone\":\"UTC0\",\"time_timezone\":\"UTC1\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"wifi_password\":\"short\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"llm_api_key\":\"********\"}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":99}}", ESP_ERR_INVALID_STATE);
    reject_patch(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0.5}}", ESP_ERR_INVALID_ARG);
    reject_patch(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0,\"time\":0}}", ESP_ERR_INVALID_ARG);

    root = run_patch(handle, "{\"time_timezone\":\"UTC0\",\"_revisions\":{\"time\":0}}", true);
    TEST_ASSERT_EQUAL_DOUBLE(1.0, number_field(provider_status(root, "time"), "revision"));
    TEST_ASSERT_EQUAL_DOUBLE(1.0, number_field(provider_status(root, "time"), "active_revision"));
    TEST_ASSERT_EQUAL_STRING("UTC0", s_actual_timezone);
    TEST_ASSERT_TRUE(s_applied[0] == 1 && !s_applied[1] && !s_applied[2]);
    cJSON_Delete(root);

    reject_patch(handle, "{\"time_timezone\":\"UTC1\",\"_revisions\":{\"time\":0}}", ESP_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_get_string(store, "llm_api_key", buffer, sizeof(buffer), ""));
    TEST_ASSERT_EQUAL_STRING("stale-secret", buffer);

    unsigned calls = s_applied[0];
    root = run_patch(handle, "{\"time_timezone\":\"UTC0\"}", true);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL_UINT(calls, s_applied[0]);

    s_fail_apply = 1;
    root = run_patch(handle, "{\"time_timezone\":\"UTC1\"}", false);
    TEST_ASSERT_EQUAL_STRING("UTC0", s_actual_timezone);
    TEST_ASSERT_EQUAL_DOUBLE(1.0, number_field(provider_status(root, "time"), "revision"));

    bool done = false;
    esp_err_t result = ESP_OK;
    uint32_t failed = (uint32_t)cJSON_GetObjectItem(root, "operation_id")->valuedouble;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_operation_result(handle, failed, &done, &result));
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_EQUAL(ESP_FAIL, result);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_operation_result(handle, failed + 1, &done, &result));
    cJSON_Delete(root);

    mock_nvs_fail_commit();
    root = run_patch(handle, "{\"time_timezone\":\"UTC2\"}", false);
    cJSON_Delete(root);
    time_settings_t time_cfg;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "time", &time_cfg, sizeof(time_cfg)));
    TEST_ASSERT_EQUAL_STRING("UTC0", time_cfg.time_timezone);
    TEST_ASSERT_EQUAL_STRING("UTC0", s_actual_timezone);

    mock_nvs_fail_write("cfg_time");
    root = run_patch(handle, "{\"time_timezone\":\"UTC3\"}", false);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "time", &time_cfg, sizeof(time_cfg)));
    TEST_ASSERT_EQUAL_STRING("UTC0", time_cfg.time_timezone);

    mock_fail_next_task();
    reject_patch(handle, "{\"time_timezone\":\"UTC4\"}", ESP_ERR_NO_MEM);

    // Reads stay responsive during an asynchronous native apply; another writer is rejected.
    atomic_store(&s_hold_apply, true);
    atomic_store(&s_in_apply, false);
    cJSON *patch = cJSON_Parse("{\"time_timezone\":\"UTC5\"}");
    TEST_ASSERT_NOT_NULL(patch);
    uint32_t operation = 0;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_submit(handle, patch, &operation, NULL));
    while (!atomic_load(&s_in_apply)) {
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_json(handle, "wifi", NULL, &root));
    TEST_ASSERT_FALSE(cJSON_HasObjectItem(cJSON_GetObjectItem(root, "_meta"), "pending_operation_id"));
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_json(handle, "time", NULL, &root));
    TEST_ASSERT_EQUAL(operation, number_field(cJSON_GetObjectItem(root, "_meta"), "pending_operation_id"));
    cJSON_Delete(root);
    reject_patch(handle, "{\"time_timezone\":\"UTC6\"}", ESP_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_operation_result(handle, operation, &done, &result));
    TEST_ASSERT_FALSE(done);
    TEST_ASSERT_EQUAL(ESP_OK, result);
    atomic_store(&s_hold_apply, false);
    root = wait_result(handle, operation);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_operation_result(handle, operation, &done, &result));
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_EQUAL(ESP_OK, result);

    for (unsigned i = 0; i < 20; ++i) {
        char patch_text[96];
        snprintf(patch_text, sizeof(patch_text), "{\"time_timezone\":\"UTC%u\"}", i);
        root = run_patch(handle, patch_text, true);
        cJSON_Delete(root);
    }

    // Repair writes a new record even when the replacement equals the default RAM value.
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_write_record(store, "cfg_time", "{\"version\":1,\"revision\":0,\"values\":{}}"));
    root = run_patch(handle, "{\"time_timezone\":\"CST-8\"}", true);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "time", &time_cfg, sizeof(time_cfg)));
    TEST_ASSERT_EQUAL_STRING("CST-8", time_cfg.time_timezone);

    s_fail_apply = 2;
    root = run_patch(handle, "{\"time_timezone\":\"UTC7\"}", false);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL_UINT(1, s_inconsistent);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read(handle, "time", &time_cfg, sizeof(time_cfg)));
    TEST_ASSERT_EQUAL_STRING("CST-8", time_cfg.time_timezone);

    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));
    wait_tasks_drained();

    // A compiled but unregistered module saves its own settings without a false live-success report.
    TEST_ASSERT_EQUAL(ESP_OK, app_config_create(&(app_config_options_t) {
        0
    }, &handle));
    bind_all(handle, "web_search");
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_runtime_ready(handle, true));
    root = run_patch(handle, "{\"search_provider\":\"brave\"}", true);
    TEST_ASSERT_EQUAL_STRING("saved", cJSON_GetStringValue(cJSON_GetObjectItem(provider_status(root, "web_search"), "state")));
    TEST_ASSERT_EQUAL_UINT(0, s_applied[2]);
    cJSON_Delete(root);
    char field_buf[32];
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read_field(handle, "web_search", "search_provider", field_buf, sizeof(field_buf)));
    TEST_ASSERT_EQUAL_STRING("brave", field_buf);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, app_config_read_field(handle, "web_search", "search_provider", field_buf, 3));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_field(handle, "web_search", "no_such_field", field_buf, sizeof(field_buf)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_read_field(handle, "unknown", "search_provider", field_buf, sizeof(field_buf)));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_delete(store));
    TEST_ASSERT_EQUAL(ESP_OK, settings_store_delete(other));
}

TEST_CASE("claw_service_ref prevents replacement or free while a borrower is active", "[app_config]")
{
    claw_service_ref_handle_t reference = NULL;
    int first = 1;
    int second = 2;
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_create(&reference));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(reference, &first));
    TEST_ASSERT_EQUAL_PTR(&first, claw_service_ref_acquire(reference));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_service_ref_quiesce(reference, 0));
    TEST_ASSERT_NULL(claw_service_ref_acquire(reference));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_service_ref_set(reference, &second));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(reference, &first));
    TEST_ASSERT_EQUAL_PTR(&first, claw_service_ref_acquire(reference));
    claw_service_ref_release(reference);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_service_ref_quiesce(reference, 0));
    claw_service_ref_release(reference);
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_quiesce(reference, 0));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(reference, &second));
    TEST_ASSERT_EQUAL_PTR(&second, claw_service_ref_acquire(reference));
    claw_service_ref_release(reference);
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_delete(reference));
}

typedef struct {
    unsigned count;
    bool saw_display_brightness;
    bool saw_audio_output_volume;
    bool saw_time_timezone;
    bool saw_disallowed;
} public_iter_ctx_t;

typedef struct {
    unsigned count;
    bool saw_display_brightness;
    bool saw_audio_output_volume;
    bool saw_time_timezone;
    bool time_timezone_ok;
    bool saw_disallowed;
} public_schema_ctx_t;

static void record_public_field(const settings_field_t *field, const char *value, void *arg)
{
    public_iter_ctx_t *ctx = arg;
    (void)value;
    ++ctx->count;
    if ((field->flags & SETTINGS_LUA_PUBLIC) == 0 || (field->flags & SETTINGS_SECRET) != 0) {
        ctx->saw_disallowed = true;
    }
    if (strcmp(field->name, "display_brightness") == 0) {
        ctx->saw_display_brightness = true;
    } else if (strcmp(field->name, "audio_output_volume") == 0) {
        ctx->saw_audio_output_volume = true;
    } else if (strcmp(field->name, "time_timezone") == 0) {
        ctx->saw_time_timezone = true;
    }
}

static void record_public_schema(const settings_field_t *field, void *arg)
{
    public_schema_ctx_t *ctx = arg;
    ++ctx->count;
    if ((field->flags & SETTINGS_LUA_PUBLIC) == 0 || (field->flags & SETTINGS_SECRET) != 0) {
        ctx->saw_disallowed = true;
    }
    if (strcmp(field->name, "display_brightness") == 0) {
        ctx->saw_display_brightness = true;
    } else if (strcmp(field->name, "audio_output_volume") == 0) {
        ctx->saw_audio_output_volume = true;
    } else if (strcmp(field->name, "time_timezone") == 0) {
        ctx->saw_time_timezone = true;
        ctx->time_timezone_ok = (field->type == SETTINGS_TEXT && field->fallback && strcmp(field->fallback, "CST-8") == 0);
    }
}

TEST_CASE("app_config exposes only SETTINGS_LUA_PUBLIC non-secret fields", "[app_config]")
{
    app_config_handle_t handle = create_config(true);
    wait_tasks_drained();

    const char *component = NULL;
    char buf[64];

    // Secrets and internal fields must never be exposed through public helpers.
    TEST_ASSERT_NULL(app_config_find_public_field("llm_api_key", &component));
    TEST_ASSERT_NULL(app_config_find_public_field("wifi_password", &component));
    TEST_ASSERT_NULL(app_config_find_public_field("llm_model", &component));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_public_field(handle, "llm_api_key", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_public_field(handle, "wifi_password", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_public_field(handle, "llm_model", buf, sizeof(buf)));

    TEST_ASSERT_NOT_NULL(app_config_find_public_field("time_timezone", &component));
    TEST_ASSERT_EQUAL_STRING("time", component);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read_public_field(handle, "time_timezone", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("CST-8", buf);

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
    TEST_ASSERT_NOT_NULL(app_config_find_public_field("display_brightness", &component));
    TEST_ASSERT_EQUAL_STRING("display", component);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read_public_field(handle, "display_brightness", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("80", buf);
#else
    TEST_ASSERT_NULL(app_config_find_public_field("display_brightness", &component));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_public_field(handle, "display_brightness", buf, sizeof(buf)));
#endif

#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    TEST_ASSERT_NOT_NULL(app_config_find_public_field("audio_output_volume", &component));
    TEST_ASSERT_EQUAL_STRING("audio", component);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_read_public_field(handle, "audio_output_volume", buf, sizeof(buf)));
#else
    TEST_ASSERT_NULL(app_config_find_public_field("audio_output_volume", &component));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_read_public_field(handle, "audio_output_volume", buf, sizeof(buf)));
#endif

    public_iter_ctx_t iter = {0};
    TEST_ASSERT_EQUAL(ESP_OK, app_config_foreach_public(handle, record_public_field, &iter));
    TEST_ASSERT_FALSE(iter.saw_disallowed);
    TEST_ASSERT_TRUE(iter.saw_time_timezone);
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
    TEST_ASSERT_TRUE(iter.saw_display_brightness);
#else
    TEST_ASSERT_FALSE(iter.saw_display_brightness);
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    TEST_ASSERT_TRUE(iter.saw_audio_output_volume);
#else
    TEST_ASSERT_FALSE(iter.saw_audio_output_volume);
#endif

    public_schema_ctx_t schema_iter = {0};
    app_config_foreach_public_schema(record_public_schema, &schema_iter);
    TEST_ASSERT_FALSE(schema_iter.saw_disallowed);
    TEST_ASSERT_TRUE(schema_iter.saw_time_timezone);
    TEST_ASSERT_TRUE(schema_iter.time_timezone_ok);
    TEST_ASSERT_EQUAL_UINT(iter.count, schema_iter.count);
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
    TEST_ASSERT_TRUE(schema_iter.saw_display_brightness);
#else
    TEST_ASSERT_FALSE(schema_iter.saw_display_brightness);
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    TEST_ASSERT_TRUE(schema_iter.saw_audio_output_volume);
#else
    TEST_ASSERT_FALSE(schema_iter.saw_audio_output_volume);
#endif

    TEST_ASSERT_EQUAL(ESP_OK, app_config_delete(handle, 1000));
}
