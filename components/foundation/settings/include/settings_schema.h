/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "settings_store.h"
typedef enum { SETTINGS_TEXT, SETTINGS_BOOL, SETTINGS_UINT } settings_field_type_t;
enum { SETTINGS_SECRET = 1 };
typedef struct {
    const char *name, *legacy_key, *fallback;
    size_t offset, size;
    settings_field_type_t type;
    unsigned flags;
    const char *choices; // Pipe-separated values; empty enum value is allowed.
    uint32_t minimum, maximum;
} settings_field_t;
typedef struct {
    const char *id, *record_key;
    size_t size;
    const settings_field_t *fields;
    size_t field_count;
    esp_err_t (*validate)(const void *config, const char **message);
} settings_schema_t;
#define SETTINGS_DECLARE_FIELD(name, key, size, fallback, type, flags, choices, min, max) char name[size];
#define SETTINGS_DEFINE_FIELD(name, key, size, fallback, type, flags, choices, min, max) \
    {#name, key, fallback, offsetof(SETTINGS_CONFIG_TYPE, name), size, type, flags, choices, min, max},
#define SETTINGS_SCHEMA(id_, key_, type_, fields_, validate_) \
    {id_, key_, sizeof(type_), fields_, sizeof(fields_) / sizeof((fields_)[0]), validate_}
const settings_field_t *settings_schema_find(const settings_schema_t *schema, const char *name);
esp_err_t settings_schema_load(settings_store_handle_t store, const settings_schema_t *schema, void *out, uint32_t *revision);
esp_err_t settings_schema_save(settings_store_handle_t store, const settings_schema_t *schema, const void *config, uint32_t revision);
esp_err_t settings_schema_patch(const settings_schema_t *schema, void *config, const cJSON *patch, const char **message);
esp_err_t settings_schema_validate(const settings_schema_t *schema, const void *config, const char **message);
// String wire values preserve existing clients. Secret placeholders are read-only.
esp_err_t settings_schema_json(const settings_schema_t *schema, const void *config, cJSON *out, bool secrets);
