/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

/** @brief Theme directory name capacity including the terminator. */
#define CLAW_THEME_ID_CAPACITY 32
/** @brief Theme display name capacity including the terminator. */
#define CLAW_THEME_NAME_CAPACITY 64

/** @brief Theme identity shared by the desktop and its clients without decoded assets. */
typedef struct {
    char id[CLAW_THEME_ID_CAPACITY];     /*!< Built-in or directory ID */
    char name[CLAW_THEME_NAME_CAPACITY]; /*!< Display name, falling back to the ID */
} claw_theme_info_t;
