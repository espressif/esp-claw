/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Major firmware version number
 */
#define CLAW_VERSION_MAJOR 0

/**
 * @brief Minor firmware version number
 */
#define CLAW_VERSION_MINOR 1

/**
 * @brief Patch firmware version number
 */
#define CLAW_VERSION_PATCH 0

/**
 * @brief Encode major, minor, and patch numbers into a comparable integer version
 */
#define CLAW_VERSION_VAL(major, minor, patch) (((major) << 16) | ((minor) << 8) | (patch))

/**
 * @brief Encoded integer version of the current firmware build
 */
#define CLAW_VERSION CLAW_VERSION_VAL(CLAW_VERSION_MAJOR, CLAW_VERSION_MINOR, CLAW_VERSION_PATCH)

/**
 * @brief Get the semantic firmware version string (`major.minor.patch`)
 *
 * @return Static NUL-terminated version string
 */
const char *claw_get_version(void);

/**
 * @brief Get the build-time Git revision string
 *
 * @return Static NUL-terminated Git version string, or `"unknown"` if not injected at build time
 */
const char *claw_get_git_version(void);

#ifdef __cplusplus
}
#endif
