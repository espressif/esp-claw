/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *api_key;
    const char *backend_type;
    const char *model;
    const char *base_url;
    const char *auth_type;
    const char *max_tokens_field;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool supports_vision;
    bool image_remote_url_only;
} llm_inspect_config_t;

typedef struct lua_llm_inspect_t *lua_llm_inspect_handle_t;
// The registered module owns the handle. The application may borrow it until runtime deletion.
esp_err_t lua_module_llm_inspect_register(claw_lua_runtime_handle_t runtime,
                                          const llm_inspect_config_t *config, lua_llm_inspect_handle_t *out_handle);
esp_err_t lua_module_llm_inspect_configure(lua_llm_inspect_handle_t handle, const llm_inspect_config_t *config);

#ifdef __cplusplus
}
#endif
