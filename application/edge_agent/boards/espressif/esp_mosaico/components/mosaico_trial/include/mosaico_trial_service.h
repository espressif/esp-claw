/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "llm_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mosaico_trial_service_t *mosaico_trial_service_handle_t;

/* Callbacks and returned handles must outlive the active worker until delete() completes. */
esp_err_t mosaico_trial_service_create(const claw_llm_trial_callbacks_t *callbacks,
                                       mosaico_trial_service_handle_t *out);
esp_err_t mosaico_trial_service_enable(mosaico_trial_service_handle_t handle,
                                       const llm_settings_t *settings,
                                       bool at_boot);
void mosaico_trial_service_pause(mosaico_trial_service_handle_t handle);
esp_err_t mosaico_trial_service_delete(mosaico_trial_service_handle_t handle, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
