/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include "display_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Most rectangles one display_presenter_submit() call carries */
#define DISPLAY_PRESENTER_MAX_BLITS 4

/**
 * @brief Background sender of RAW blits, so a frame is sent while the next one is drawn
 *
 * Owned by one display and used from its owner task. Sources stay borrowed until the transfer finishes.
 */
typedef struct display_presenter_t *display_presenter_handle_t;

/**
 * @brief Start a presenter task for a RAW session
 *
 * @param[in]  session        Exclusive RAW session, which must outlive the presenter
 * @param[out] ret_presenter  Created presenter, or NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  session or ret_presenter is NULL
 *       - ESP_ERR_NO_MEM       Task or synchronization objects could not be created
 */
esp_err_t display_presenter_create(display_service_session_handle_t session, display_presenter_handle_t *ret_presenter);

/**
 * @brief Wait for the transfer in flight, then stop the task and free the presenter; NULL is ignored
 */
void display_presenter_delete(display_presenter_handle_t presenter);

/**
 * @brief Queue blits after the previous ones finish; their sources must stay unchanged until the next wait
 *
 * @param[in] presenter  Presenter
 * @param[in] blits      Blits with wait set, sent in order
 * @param[in] count      Number of blits, in [1, DISPLAY_PRESENTER_MAX_BLITS]
 *
 * @return
 *       - ESP_OK               Queued
 *       - ESP_ERR_INVALID_ARG  Invalid arguments
 *       - Others               The previous transfer failed; nothing was queued
 */
esp_err_t display_presenter_submit(display_presenter_handle_t presenter, const display_service_raw_blit_t *blits, size_t count);

/**
 * @brief Wait until queued blits are sent
 *
 * @return
 *       - ESP_OK  Nothing in flight, or the last transfer succeeded
 *       - Others  Error from display_service_session_raw_blit() for the last transfer
 */
esp_err_t display_presenter_wait(display_presenter_handle_t presenter);

#ifdef __cplusplus
}
#endif
