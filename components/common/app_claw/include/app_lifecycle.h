// Application-only shutdown coordinator: admission leases and one retained
// cleanup worker. It does not register or dispatch business operations.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct app_lifecycle_t *app_lifecycle_handle_t;
typedef struct {
    esp_err_t (*drain)(void *ctx, int64_t deadline_us);
    void *ctx;
} app_lifecycle_config_t;
esp_err_t app_lifecycle_create(const app_lifecycle_config_t *config, app_lifecycle_handle_t *out);
esp_err_t app_lifecycle_open(app_lifecycle_handle_t handle);
bool app_lifecycle_acquire(app_lifecycle_handle_t handle);
void app_lifecycle_release(app_lifecycle_handle_t handle);
// Close admission immediately; the worker waits for existing leases before
// drain(). A timeout retains the worker and every dependency for a later retry.
esp_err_t app_lifecycle_stop(app_lifecycle_handle_t handle, uint32_t timeout_ms);
uint32_t app_lifecycle_remaining_ms(int64_t deadline_us);
// Caller must also quiesce lifecycle API users. Requires closed and drained.
esp_err_t app_lifecycle_delete(app_lifecycle_handle_t handle);
