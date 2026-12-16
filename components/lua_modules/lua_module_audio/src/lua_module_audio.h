/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include "sdkconfig.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "lua.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Worker stack budget for synchronous codecs, including Lua call overhead. */
#define LUA_AUDIO_TASK_STACK_BYTES (48 * 1024)

/** @brief Audio resource admission owner; it must outlive every borrowing Lua runtime. */
typedef struct audio_service *audio_service_handle_t;

/** @brief Limits shared by media decoders and native players. */
typedef struct {
    size_t max_instances; /*!< Maximum concurrent native media engines */
} audio_service_config_t;

/** @brief Default audio resource admission configuration. */
#define AUDIO_SERVICE_DEFAULT_CONFIG() {.max_instances = CONFIG_AUDIO_PLAYBACK_MAX_INSTANCES}

/**
 * @brief Create an audio admission owner without starting tasks or opening hardware
 * @param[in] config Instance limits; must not be NULL
 * @param[out] out Created owner, NULL on failure; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG NULL argument or max_instances outside 1..4
 *       - ESP_ERR_NO_MEM Allocation failed
 */
esp_err_t audio_service_create(const audio_service_config_t *config, audio_service_handle_t *out);

/**
 * @brief Delete an idle owner after its borrowing runtimes and media engines have ended
 * @param[in] service Owner, or NULL for a no-op
 * @return
 *       - ESP_OK On success or NULL
 *       - ESP_ERR_INVALID_STATE Engines remain admitted; the owner stays alive
 */
esp_err_t audio_service_delete(audio_service_handle_t service);

/**
 * @brief Query admission capacity and current use
 * @param[in] service Owner; must not be NULL
 * @param[out] total Configured capacity; must not be NULL
 * @param[out] used Admitted engines; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Any argument is NULL
 */
esp_err_t audio_service_get_usage(audio_service_handle_t service, size_t *total, size_t *used);

/**
 * @brief Open the audio Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_audio(lua_State *L);

/**
 * @brief Register audio, including its utils table, with the Lua runtime
 * @note Configure runtime task_stack_bytes to at least LUA_AUDIO_TASK_STACK_BYTES for codecs.
 *
 * @param[in] runtime  Lua runtime handle; must not be NULL
 * @param[in] service  Borrowed audio owner, which must not be NULL and must outlive runtime
 *
 * @return
 *       - ESP_OK  On success
 *       - ESP_ERR_INVALID_ARG NULL runtime or service
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_audio_register(claw_lua_runtime_handle_t runtime, audio_service_handle_t service);

/**
 * @brief Lua module descriptor for the audio module
 */
extern const claw_lua_module_desc_t lua_module_audio_desc;

#ifdef __cplusplus
}
#endif
