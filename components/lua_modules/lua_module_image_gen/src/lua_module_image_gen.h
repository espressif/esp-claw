/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "claw_lua_module.h"
#include "image_gen_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Runtime configuration for the `image_gen` image generation backend
 */
typedef struct {
    const char *api_key;      /*!< API key string; required unless auth_type is `"none"` */
    const char *backend_type; /*!< Backend identifier (`"openai_images"`, `"gemini"`, or `"dashscope"`) */
    const char *model;        /*!< Model identifier */
    const char *base_url;     /*!< Base HTTP/HTTPS endpoint URL */
    const char *auth_type;    /*!< Authentication scheme (`"bearer"`, `"api-key"`, or `"none"`); empty defaults per backend */
    uint32_t timeout_ms;      /*!< Default HTTP timeout in milliseconds (<= INT_MAX); 0 uses default */
    size_t max_input_bytes;   /*!< Maximum input image file size in bytes; 0 uses default */
    size_t max_output_bytes;  /*!< Maximum generated image file size in bytes; 0 uses default */
} image_gen_config_t;

/**
 * @brief Handle for the registered `image_gen` Lua module
 *
 *        Owned by the registered module; the application may borrow it until runtime deletion.
 */
typedef struct lua_image_gen_t *lua_image_gen_handle_t;

/**
 * @brief Convert persisted image generation settings into a runtime module configuration
 *
 * @param[in]  settings  Persisted settings record
 * @param[out] config    Output runtime configuration borrowing strings from settings
 */
void image_gen_settings_to_config(const image_gen_settings_t *settings, image_gen_config_t *config);

/**
 * @brief Register the `image_gen` module with a Lua runtime
 *
 * @param[in]  runtime     Lua runtime handle
 * @param[in]  config      Initial backend configuration; all-empty endpoint/credential fields leave the module unconfigured
 * @param[out] out_handle  Borrowed module handle on success, cleared to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime, config, or out_handle is NULL, timeout_ms > INT_MAX, or required fields are missing
 *       - ESP_ERR_NOT_SUPPORTED  config->backend_type is unsupported
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `image_gen` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_image_gen_register(claw_lua_runtime_handle_t runtime,
                                        const image_gen_config_t *config,
                                        lua_image_gen_handle_t *out_handle);

/**
 * @brief Replace the active backend configuration of the `image_gen` module
 *
 *        All-empty api_key, backend_type, base_url, and model fields disable image generation.
 *        An in-flight call continues using its snapshot and releases the previous configuration
 *        upon completion.
 *
 * @param[in] handle  Borrowed `image_gen` module handle
 * @param[in] config  New backend configuration
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or config is NULL, timeout_ms > INT_MAX, or required fields are missing
 *       - ESP_ERR_NOT_SUPPORTED  config->backend_type is unsupported
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_image_gen_configure(lua_image_gen_handle_t handle, const image_gen_config_t *config);

#ifdef __cplusplus
}
#endif
