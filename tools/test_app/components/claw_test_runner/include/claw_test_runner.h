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
 * @brief Get the writable root directory owned by the running test case
 *
 * The runner provides app_main(): it prepares the root (a FATFS partition on chips, a host directory on linux),
 * empties it before every Unity test case and then serves the Unity menu.
 *
 * @return Absolute path of an existing, empty-at-case-start directory
 */
const char *claw_test_runner_root(void);

/**
 * @brief Optional per-case setup hook, called by the runner's setUp() after the root has been emptied
 *
 * The default implementation does nothing; a test app overrides it by defining this function.
 */
void claw_test_case_setup(void);

/**
 * @brief Optional per-case teardown hook, called by the runner's tearDown()
 *
 * The default implementation does nothing; a test app overrides it by defining this function.
 */
void claw_test_case_teardown(void);

#ifdef __cplusplus
}
#endif
