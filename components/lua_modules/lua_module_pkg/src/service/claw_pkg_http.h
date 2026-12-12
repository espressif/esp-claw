/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_pkg.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create the HTTPS transport of the package manager
 *
 *        Keeps one connection alive across requests to the same host and verifies servers against the
 *        certificate bundle. The transport is not thread-safe; only the package worker uses it.
 *
 * @param[out] out  Transport whose ctx is owned by the caller until claw_pkg_http_delete()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_pkg_http_create(claw_pkg_transport_t *out);

/**
 * @brief Close the connection and free a transport created by claw_pkg_http_create()
 *
 * @param[in,out] transport  Transport to delete; its fields are cleared. NULL is ignored
 */
void claw_pkg_http_delete(claw_pkg_transport_t *transport);

#ifdef __cplusplus
}
#endif
