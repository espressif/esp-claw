/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "lua.h"

// Opens a budgeted VM with the firmware standard libraries; NULL when allocation fails.
lua_State *sim_runtime_open(void);
// Runs registered module cleanups, closes the VM, then files the script left open, then the module
// contexts and job state. Returns whether os.exit ran, including from cleanups and finalizers during
// close; `status` receives its exit status.
bool sim_runtime_close(lua_State *L, int *status);
// True once os.exit ran; `status` receives its exit status.
bool sim_runtime_exited(lua_State *L, int *status);
// Snapshot the VM's byte budget for system.memory().
void sim_runtime_budget_stats(lua_State *L, size_t *total, size_t *used, size_t *peak);
