/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Mosaico camera registration service. */
typedef struct mosaico_camera_service_t *mosaico_camera_service_handle_t;

/**
 * @brief Create the service, start module discovery and register a left-slot camera.
 *
 * A camera present at creation or inserted later is registered as the DVP video
 * device with its sensor awake; opening and streaming are left to V4L2 consumers.
 * Camera absence or activation failure is logged and is not an error.
 *
 * @param[out] ret_handle Created service handle.
 * @return
 * - ESP_OK  Service created.
 * - ESP_ERR_INVALID_ARG  Output pointer is NULL.
 * - ESP_ERR_NO_MEM  Allocation failed.
 * - Others  Module manager initialization or subscription failed.
 */
esp_err_t mosaico_camera_service_create(mosaico_camera_service_handle_t *ret_handle);

/**
 * @brief Stop discovery, unregister the camera and delete the service.
 *
 * @note All V4L2 consumers must close the camera before this call.
 *
 * The handle remains valid when cleanup fails so the caller can retry.
 *
 * @param[in] handle Service handle.
 * @return
 * - ESP_OK  Service deleted.
 * - ESP_ERR_INVALID_ARG  Handle is NULL.
 * - Others  Unsubscription or camera cleanup failed.
 */
esp_err_t mosaico_camera_service_delete(mosaico_camera_service_handle_t handle);

#ifdef __cplusplus
}
#endif
