/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "iris_ota_support.h"

/* Overrides the weak hook in main.c; Iris owns the application USB link. */
void edge_agent_board_start(void)
{
    iris_ota_support_start();
}
