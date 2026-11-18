/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "wifi_settings.h"
#include "time_settings.h"
#include "settings_schema.h"
#define APP_CONFIG_RUNTIME_FORMAT "2"
#define APP_CONFIG_STR_LEN 320
typedef struct app_config_t *app_config_handle_t;
// ESP_ERR_NOT_SUPPORTED means "saved, not live": the owning service is not running.
typedef esp_err_t (*app_config_apply_fn)(const void *next, const void *previous, void *ctx);
typedef struct { void (*on_inconsistent)(const char *component, void *ctx); void *ctx; } app_config_options_t;
typedef struct {
    char runtime_format[8];
    char enabled_cap_groups[320], llm_visible_cap_groups[320];
    bool enabled_cap_groups_present, llm_visible_cap_groups_present;
} app_config_migration_t;
// The application owns this object, its on-demand management worker and NVS handle.
esp_err_t app_config_create(const app_config_options_t *options, app_config_handle_t *out);
esp_err_t app_config_delete(app_config_handle_t handle, uint32_t timeout_ms);
esp_err_t app_config_read(app_config_handle_t handle, const char *component, void *out, size_t size);
// Only bound components apply live; a bound runtime component counts as available. ctx is borrowed until
// delete, and apply runs on the configuration worker.
esp_err_t app_config_bind(app_config_handle_t handle, const char *component, app_config_apply_fn apply, void *ctx);
esp_err_t app_config_get_format(app_config_handle_t handle, char *out, size_t size);
esp_err_t app_config_set_runtime_ready(app_config_handle_t handle, bool ready);
esp_err_t app_config_load_migration(app_config_handle_t handle, app_config_migration_t *out);
// Filtered reads allocate only one component value at a time. Output includes revisions/status.
esp_err_t app_config_get_json(app_config_handle_t handle, const char *groups, const char *fields, cJSON **out);
// patch ownership transfers only on success. Optional _revisions maps component IDs to revisions.
// A batch is a sequence of component transactions, not an all-component transaction.
esp_err_t app_config_submit(app_config_handle_t handle, cJSON *patch, uint32_t *operation, const char **message);
esp_err_t app_config_operation_json(app_config_handle_t handle, uint32_t operation, cJSON **out);
