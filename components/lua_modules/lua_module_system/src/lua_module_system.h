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
#include "claw_lua_module_registry.h"
#include "claw_restart.h"
#include "claw_theme.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "system" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_system(lua_State *L);

/**
 * @brief Optional desktop bindings. Supply all callbacks and ctx to expose system.theme.
 *
 * Queries return snapshots without holding the display lock. Submit and poll never wait
 * for the settings transaction; the Lua job owns the interruptible wait.
 */
typedef struct {
    esp_err_t (*list)(claw_theme_info_t **items, size_t *count); /*!< Caller frees the returned array with free(). */
    esp_err_t (*current)(claw_theme_info_t *out); /*!< Copy the actual theme, including any fallback. */
    esp_err_t (*submit)(void *ctx, const char *id, uint32_t *operation); /*!< Submit a borrowed ID or return ESP_ERR_INVALID_STATE when busy. */
    esp_err_t (*poll)(void *ctx, uint32_t operation, bool *done, esp_err_t *result); /*!< Return ESP_ERR_NOT_FOUND for a superseded operation. */
    void *ctx; /*!< Borrowed settings context; must outlive the Lua runtime. */
} lua_system_theme_config_t;

/**
 * @brief Snapshot of backlight capability and brightness for system.backlight.info()
 */
typedef struct {
    bool supported;
    bool dimmable;
    uint8_t brightness;
} lua_system_backlight_info_t;

/**
 * @brief Optional backlight bindings; supply get_info and set_live to expose system.backlight
 */
typedef struct {
    esp_err_t (*get_info)(lua_system_backlight_info_t *out);
    esp_err_t (*set_live)(uint8_t percent);
} lua_system_backlight_config_t;

/**
 * @brief Optional application integrations of the "system" module; zero-initialize unused fields
 */
typedef struct {
    claw_restart_handle_t restart; /*!< Borrowed restart scheduler, outliving the runtime; enables system.restart() and system.cancel_restart() */
    lua_system_theme_config_t theme; /*!< Leave zeroed when the desktop is unavailable. */
    lua_system_backlight_config_t backlight; /*!< Leave zeroed when backlight control is unavailable. */
    bool (*haptic_click)(void); /*!< Optional short haptic click callback. */
} lua_module_system_config_t;

/**
 * @brief Register the "system" Lua module with optional application integrations
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] config   Optional integrations copied at registration; may be NULL
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config);

/**
 * @brief Module registry descriptor for "system"
 *
 *        Optionally bind ctx to a const lua_module_system_config_t that stays valid until installation.
 */
extern const claw_lua_module_desc_t lua_module_system_desc;

#ifdef __cplusplus
}
#endif
