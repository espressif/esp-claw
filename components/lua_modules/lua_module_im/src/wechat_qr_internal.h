/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_wechat_qr.h"
#include "wechat_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#define WECHAT_QR_CODE_BYTES 96
#define WECHAT_QR_TTL_MS (5 * 60 * 1000)
#define WECHAT_QR_ATTEMPTS 3
#define WECHAT_QR_REDIRECTS 4
#define WECHAT_QR_IDLE_MS 50
#define WECHAT_QR_POLL_GAP_MS 1000
#define WECHAT_QR_LOCK_MS 1000
struct wechat_qr_job_t {
    uint32_t generation;
    unsigned attempts, redirects;
    int64_t code_started;
    char code[WECHAT_QR_CODE_BYTES], base[160];
};
struct claw_im_wechat_qr_t {
    SemaphoreHandle_t lifecycle, mutex;
    atomic_bool live, closing;
    atomic_uint generation;
    claw_im_wechat_api_handle_t api;
    claw_im_wechat_qr_status_t status; // Mutex-owned, never borrowed by the worker during IO.
    char initial_base[160];            // Immutable.
    struct wechat_qr_job_t job;        // Worker-owned.
};
void wechat_qr_worker(void *ctx);
void wechat_qr_status_set_locked(claw_im_wechat_qr_handle_t h, const char *status, const char *message);
