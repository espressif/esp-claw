/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum buffer size for a resource key string, including the NUL terminator
 */
#define CLAW_HW_KEY_SIZE 48

/**
 * @brief Maximum buffer size for a claim owner name, including the NUL terminator
 */
#define CLAW_HW_OWNER_SIZE 48

/**
 * @brief Sentinel value representing an invalid or absent claim ID
 */
#define CLAW_HW_CLAIM_INVALID UINT64_C(0)

/**
 * @brief Error code returned when claiming an exclusive resource that is already in use
 */
#define CLAW_HW_ERR_CONFLICT ((esp_err_t)0x7c01)

/**
 * @brief Hardware resource registry handle
 *
 *        Tracks explicit resource registrations and atomic usage claims.
 */
typedef struct claw_hw_registry_t *claw_hw_registry_handle_t;

/**
 * @brief Non-zero identifier for an active hardware resource claim
 */
typedef uint64_t claw_hw_claim_id_t;

/**
 * @brief Sharing policy for a registered hardware resource
 */
typedef enum {
    CLAW_HW_EXCLUSIVE = 0, /*!< Only one active claim may hold the resource at a time */
    CLAW_HW_SHARED         /*!< Multiple concurrent claims may share the resource */
} claw_hw_policy_t;

/**
 * @brief Descriptor for registering a hardware resource
 */
typedef struct {
    const char *resource;    /*!< Canonical resource key built with claw_hw_key_*() */
    claw_hw_policy_t policy; /*!< Sharing policy for the resource */
} claw_hw_resource_config_t;

/**
 * @brief Configuration for an atomic resource claim
 */
typedef struct {
    const char *owner;            /*!< Non-empty owner label shorter than CLAW_HW_OWNER_SIZE */
    const char *const *resources; /*!< Array of canonical resource keys to claim */
    size_t resource_count;        /*!< Number of entries in resources */
} claw_hw_claim_config_t;

/**
 * @brief Snapshot row describing a registered resource or active claim binding
 */
typedef struct {
    claw_hw_claim_id_t claim_id;     /*!< Active claim ID, or CLAW_HW_CLAIM_INVALID when free */
    char resource[CLAW_HW_KEY_SIZE]; /*!< Canonical resource key */
    char owner[CLAW_HW_OWNER_SIZE];  /*!< Owner label for this claim, or empty string when free */
    claw_hw_policy_t policy;         /*!< Sharing policy of the resource */
    size_t users;                    /*!< Total number of active claims holding the resource */
} claw_hw_entry_t;

/**
 * @brief Create a hardware resource registry
 *
 * @param[out] ret_handle  Created registry handle, cleared to NULL on error
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_hw_registry_create(claw_hw_registry_handle_t *ret_handle);

/**
 * @brief Delete a hardware resource registry
 *
 * @note Requires an empty registry and no concurrent callers.
 *
 * @param[in] handle  Registry handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Registry still has registered resources or active claims
 */
esp_err_t claw_hw_registry_delete(claw_hw_registry_handle_t handle);

/**
 * @brief Atomically register a batch of hardware resources
 *
 *        All entries succeed or none are added. Dynamic `i2c_addr:` keys cannot be registered directly.
 *
 * @param[in] handle     Registry handle
 * @param[in] resources  Array of resource descriptors
 * @param[in] count      Number of descriptors in resources
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or resources is NULL, count is 0, or a key/policy is invalid or duplicated
 *       - ESP_ERR_INVALID_STATE  One or more resources are already registered
 *       - ESP_ERR_NO_MEM         Out of memory while growing internal tables
 */
esp_err_t claw_hw_registry_register(claw_hw_registry_handle_t handle, const claw_hw_resource_config_t *resources, size_t count);

/**
 * @brief Atomically unregister a batch of hardware resources
 *
 *        All entries succeed or none are removed.
 *
 * @param[in] handle     Registry handle
 * @param[in] resources  Array of resource keys to unregister
 * @param[in] count      Number of keys in resources
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or resources is NULL, count is 0, or a key is invalid or duplicated
 *       - ESP_ERR_NOT_FOUND      One or more resources are not registered
 *       - ESP_ERR_INVALID_STATE  A resource is currently claimed or has active child I2C address claims
 */
esp_err_t claw_hw_registry_unregister(claw_hw_registry_handle_t handle, const char *const *resources, size_t count);

/**
 * @brief Atomically claim a batch of hardware resources
 *
 *        Canonical `i2c_addr:<port>:<hex>` keys require a registered `i2c_bus:<port>` and are
 *        created dynamically as exclusive resources.
 *
 * @param[in]  handle  Registry handle
 * @param[in]  config  Claim configuration
 * @param[out] ret_id  Claim ID on success, set to CLAW_HW_CLAIM_INVALID on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid handle, config, ret_id, owner, key list, or `i2c_addr:` syntax
 *       - ESP_ERR_NOT_FOUND      A requested resource or parent I2C bus is not registered
 *       - CLAW_HW_ERR_CONFLICT   An exclusive resource is already claimed
 *       - ESP_ERR_INVALID_STATE  Claim ID space exhausted
 *       - ESP_ERR_NO_MEM         Out of memory while growing internal tables
 */
esp_err_t claw_hw_registry_claim(claw_hw_registry_handle_t handle, const claw_hw_claim_config_t *config, claw_hw_claim_id_t *ret_id);

/**
 * @brief Release an active hardware resource claim
 *
 *        Dynamic I2C address entries are removed when their last claim is released.
 *
 * @note Stop hardware access before calling this function.
 *
 * @param[in] handle  Registry handle
 * @param[in] id      Claim ID returned by claw_hw_registry_claim()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL or id is CLAW_HW_CLAIM_INVALID
 *       - ESP_ERR_NOT_FOUND    id does not match an active claim
 */
esp_err_t claw_hw_registry_release(claw_hw_registry_handle_t handle, claw_hw_claim_id_t id);

/**
 * @brief Query registered resources and their active claims
 *
 *        When capacity is smaller than the required entry count, *count is populated without
 *        writing to entries.
 *
 * @param[in]  handle    Registry handle
 * @param[in]  resource  Specific resource key to query, or NULL to select all resources
 * @param[out] entries   Destination array for query rows; may be NULL when capacity is 0
 * @param[in]  capacity  Maximum number of rows that fit in entries
 * @param[out] count     Number of rows written, or required rows on ESP_ERR_INVALID_SIZE
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   handle or count is NULL, entries is NULL with non-zero capacity, or resource is invalid
 *       - ESP_ERR_NOT_FOUND     Specified resource is not registered
 *       - ESP_ERR_INVALID_SIZE  capacity is smaller than the required entry count
 */
esp_err_t claw_hw_registry_query(claw_hw_registry_handle_t handle, const char *resource, claw_hw_entry_t *entries, size_t capacity, size_t *count);

/**
 * @brief Format a canonical GPIO resource key (`gpio:<pin>`)
 *
 * @note Always use the key builders instead of hard-coding or formatting keys at call sites.
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  pin   Non-negative GPIO pin number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_gpio(char *buf, size_t size, int pin);

/**
 * @brief Format a canonical UART bus resource key (`uart_bus:<port>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  port  Non-negative UART port number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_uart_bus(char *buf, size_t size, int port);

/**
 * @brief Format a canonical I2C controller resource key (`i2c_bus:<port>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  port  Non-negative I2C port number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_i2c_controller(char *buf, size_t size, int port);

/**
 * @brief Format a canonical I2C address resource key (`i2c_addr:<port>:<hex>`)
 *
 * @param[out] buf      Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size     Size of buf in bytes
 * @param[in]  port     Non-negative I2C port number
 * @param[in]  address  7-bit I2C address in range [0, 0x7f]
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_i2c_addr(char *buf, size_t size, int port, int address);

/**
 * @brief Format a canonical SPI bus resource key (`spi_bus:<host>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  host  Non-negative SPI host ID
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_spi_bus(char *buf, size_t size, int host);

/**
 * @brief Format a canonical I2S bus resource key (`i2s_bus:<port>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  port  Non-negative I2S port number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_i2s_bus(char *buf, size_t size, int port);

/**
 * @brief Format a canonical ADC unit resource key (`adc_unit:<unit>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  unit  Non-negative ADC unit number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_adc_unit(char *buf, size_t size, int unit);

/**
 * @brief Format a canonical ADC channel resource key (`adc_channel:<unit>:<channel>`)
 *
 * @param[out] buf      Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size     Size of buf in bytes
 * @param[in]  unit     Non-negative ADC unit number
 * @param[in]  channel  Non-negative ADC channel number
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_adc_channel(char *buf, size_t size, int unit, int channel);

/**
 * @brief Format a canonical LEDC timer resource key (`ledc_timer:<mode>:<timer>`)
 *
 * @param[out] buf    Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size   Size of buf in bytes
 * @param[in]  mode   Non-negative LEDC speed mode
 * @param[in]  timer  Non-negative LEDC timer index
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_ledc_timer(char *buf, size_t size, int mode, int timer);

/**
 * @brief Format a canonical LEDC channel resource key (`ledc_channel:<mode>:<channel>`)
 *
 * @param[out] buf      Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size     Size of buf in bytes
 * @param[in]  mode     Non-negative LEDC speed mode
 * @param[in]  channel  Non-negative LEDC channel index
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_ledc_channel(char *buf, size_t size, int mode, int channel);

/**
 * @brief Format a canonical SDMMC slot resource key (`sdmmc_slot:<slot>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  slot  Non-negative SDMMC slot index
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_sdmmc_slot(char *buf, size_t size, int slot);

/**
 * @brief Format a canonical MIPI DSI bus resource key (`dsi_bus:<bus>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  bus   Non-negative DSI bus index
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_dsi_bus(char *buf, size_t size, int bus);

/**
 * @brief Format a canonical LDO channel resource key (`ldo_channel:<channel>`)
 *
 * @param[out] buf      Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size     Size of buf in bytes
 * @param[in]  channel  Non-negative LDO channel index
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_ldo_channel(char *buf, size_t size, int channel);

/**
 * @brief Format a canonical touch controller singleton key (`touch_ctrl`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_touch_ctrl(char *buf, size_t size);

/**
 * @brief Format a canonical logical device resource key (`device:<name>`)
 *
 * @param[out] buf   Output buffer, cleared to an empty string on error when non-NULL and size > 0
 * @param[in]  size  Size of buf in bytes
 * @param[in]  name  Non-empty device name shorter than CLAW_HW_KEY_SIZE
 *
 * @return Pointer to buf on success, or NULL on invalid arguments or truncation
 */
const char *claw_hw_key_device(char *buf, size_t size, const char *name);

#ifdef __cplusplus
}
#endif
