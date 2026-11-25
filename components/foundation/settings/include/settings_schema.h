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

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Value type of a settings schema field
 */
typedef enum {
    SETTINGS_TEXT, /*!< Arbitrary NUL-terminated string */
    SETTINGS_BOOL, /*!< Boolean string (`"true"` or `"false"`) */
    SETTINGS_UINT  /*!< Base-10 unsigned integer string within [minimum, maximum] */
} settings_field_type_t;

/**
 * @brief Bit flags modifying settings field serialization and patching behavior
 */
enum {
    SETTINGS_SECRET = 1 /*!< Mask non-empty values as `"********"` when serializing without secrets */
};

/**
 * @brief Metadata descriptor for a single field in a settings configuration struct
 */
typedef struct {
    const char *name, *legacy_key, *fallback; /*!< JSON/field name, legacy NVS key, and default string */
    size_t offset, size;                      /*!< Byte offset and buffer size in the config struct */
    settings_field_type_t type;               /*!< Field validation type */
    unsigned flags;                           /*!< Bitmask of field flags (e.g. SETTINGS_SECRET) */
    const char *choices;                      /*!< Optional pipe-separated allowed values; empty string is permitted */
    uint32_t minimum, maximum;                /*!< Inclusive range bounds for SETTINGS_UINT fields */
} settings_field_t;

/**
 * @brief Schema definition for a persisted settings section
 */
typedef struct {
    const char *id, *record_key;                                   /*!< Section identifier and NVS record key */
    size_t size;                                                   /*!< Size of the backing config struct in bytes */
    const settings_field_t *fields;                                /*!< Array of field descriptors */
    size_t field_count;                                            /*!< Number of entries in fields */
    esp_err_t (*validate)(const void *config, const char **message); /*!< Optional cross-field validator callback */
} settings_schema_t;

/**
 * @brief Declare a fixed-size character array field inside a settings config struct
 */
#define SETTINGS_DECLARE_FIELD(name, key, size, fallback, type, flags, choices, min, max) char name[size];

/**
 * @brief Define a settings_field_t initializer entry using SETTINGS_CONFIG_TYPE for offsetof()
 */
#define SETTINGS_DEFINE_FIELD(name, key, size, fallback, type, flags, choices, min, max) \
    {#name, key, fallback, offsetof(SETTINGS_CONFIG_TYPE, name), size, type, flags, choices, min, max},

/**
 * @brief Define a settings_schema_t initializer from a config type and field descriptor array
 */
#define SETTINGS_SCHEMA(id_, key_, type_, fields_, validate_) \
    {id_, key_, sizeof(type_), fields_, sizeof(fields_) / sizeof((fields_)[0]), validate_}

/**
 * @brief Look up a field descriptor by name
 *
 * @param[in] schema  Settings schema
 * @param[in] name    Field name to search for
 *
 * @return Pointer to the matching descriptor, or NULL if schema/name is NULL or not found
 */
const settings_field_t *settings_schema_find(const settings_schema_t *schema, const char *name);

/**
 * @brief Load a settings struct and revision from persistent storage
 *
 *        Initializes out with schema defaults, then reads the versioned JSON record. When the
 *        record does not exist, falls back to reading each field's legacy NVS key and preserves
 *        legacy values for repair (validation runs on mutation).
 *
 * @param[in]  store     Settings store handle
 * @param[in]  schema    Settings schema
 * @param[out] out       Destination config struct of at least schema->size bytes
 * @param[out] revision  Loaded record revision, or 0 when loaded from defaults/legacy keys
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    store, schema, out, or revision is NULL
 *       - ESP_ERR_INVALID_STATE  Stored JSON record has an invalid envelope, version, or revision
 *       - ESP_ERR_INVALID_SIZE   A field value in the record is non-string or exceeds field size
 *       - Others                 Error from settings_store_read_record() or settings_store_get_string()
 */
esp_err_t settings_schema_load(settings_store_handle_t store, const settings_schema_t *schema, void *out, uint32_t *revision);

/**
 * @brief Serialize and persist a settings struct under a new revision
 *
 * @param[in] store     Settings store handle
 * @param[in] schema    Settings schema
 * @param[in] config    Config struct to persist
 * @param[in] revision  Non-zero revision number to record
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  revision is 0, or store/schema/config is NULL
 *       - ESP_ERR_NO_MEM       Out of memory building the JSON record
 *       - Others               Error from settings_store_write_record()
 */
esp_err_t settings_schema_save(settings_store_handle_t store, const settings_schema_t *schema, const void *config, uint32_t revision);

/**
 * @brief Apply a JSON object patch to a config struct and validate the result
 *
 *        Rejects unknown keys, duplicate keys, non-string or oversized values, and the read-only
 *        secret placeholder `"********"` on SETTINGS_SECRET fields.
 *
 * @param[in]     schema   Settings schema
 * @param[in,out] config   Config struct to update in place
 * @param[in]     patch    cJSON object containing string field updates
 * @param[out]    message  Optional pointer receiving an offending field name or error text; may be NULL
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid arguments, malformed patch field, or field validation failed
 *       - Others               Error returned by schema->validate()
 */
esp_err_t settings_schema_patch(const settings_schema_t *schema, void *config, const cJSON *patch, const char **message);

/**
 * @brief Validate all fields of a config struct against its schema
 *
 * @param[in]  schema   Settings schema
 * @param[in]  config   Config struct to validate
 * @param[out] message  Optional pointer cleared on entry and set to the failing field name or message; may be NULL
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  schema or config is NULL, or a field fails type/range/choice validation
 *       - Others               Error returned by schema->validate()
 */
esp_err_t settings_schema_validate(const settings_schema_t *schema, const void *config, const char **message);

/**
 * @brief Export a config struct into a cJSON object as string wire values
 *
 *        String wire values preserve compatibility with existing clients. When secrets is false,
 *        non-empty SETTINGS_SECRET fields are emitted as the read-only placeholder `"********"`.
 *
 * @param[in]     schema   Settings schema
 * @param[in]     config   Config struct to serialize
 * @param[in,out] out      Target cJSON object to populate
 * @param[in]     secrets  True to emit raw secret values, false to mask non-empty secrets
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  schema, config, or out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory adding JSON properties
 */
esp_err_t settings_schema_json(const settings_schema_t *schema, const void *config, cJSON *out, bool secrets);

#ifdef __cplusplus
}
#endif
