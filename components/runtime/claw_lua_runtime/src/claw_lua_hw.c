/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_hw.h"
#include "claw_lua_internal.h"
#include <stdlib.h>

#include <pthread.h>
#include "lauxlib.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

claw_hw_registry_handle_t claw_lua_hw_get_registry(lua_State *L)
{
    claw_lua_runtime_handle_t runtime = claw_lua_runtime_from_state(L);
    return runtime && !claw_lua_vm_cleaning(L) ? claw_lua_runtime_config(runtime)->hw_registry : NULL;
}

esp_err_t claw_lua_hw_claim(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, const char *const *keys, size_t count)
{
    if (!lease || lease->id != CLAW_HW_CLAIM_INVALID) {
        return ESP_ERR_INVALID_STATE;
    }
    lease->registry = claw_lua_hw_get_registry(L);
    if (!lease->registry) {
        return ESP_ERR_INVALID_STATE;
    }
    const claw_hw_claim_config_t config = { .owner = owner, .resources = keys, .resource_count = count };
    return claw_hw_registry_claim(lease->registry, &config, &lease->id);
}

esp_err_t claw_lua_hw_release(claw_lua_hw_lease_t *lease)
{
    if (!lease->id) {
        return ESP_OK;
    }
    esp_err_t err = claw_hw_registry_release(lease->registry, lease->id);
    if (err == ESP_OK) {
        lease->id = CLAW_HW_CLAIM_INVALID;
    }
    return err;
}

esp_err_t claw_lua_hw_claim_gpio(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, int gpio)
{
    char key[CLAW_HW_KEY_SIZE];
    const char *keys[] = { claw_hw_key_gpio(key, sizeof(key), gpio) };
    if (!keys[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_lua_hw_claim(L, lease, owner, keys, 1);
}

/* Serialize timer-backed SDK objects with their ESP_TIMER_TASK callbacks. */
struct claw_lua_hw_dispatch_t {
    pthread_mutex_t lock;
    esp_timer_handle_t timer;
    StaticSemaphore_t done_buffer;
    SemaphoreHandle_t done;
    esp_err_t (*operation)(void *);
    void *arg;
    esp_err_t result;
};

static void claw_lua_hw_timer_dispatch(void *arg)
{
    claw_lua_hw_dispatch_handle_t handle = arg;
    handle->result = handle->operation(handle->arg);
    xSemaphoreGive(handle->done);
}

esp_err_t claw_lua_hw_dispatch_create(claw_lua_hw_dispatch_handle_t *out)
{
    *out = NULL;
    claw_lua_hw_dispatch_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    if (pthread_mutex_init(&handle->lock, NULL)) {
        free(handle);
        return ESP_ERR_NO_MEM;
    }
    handle->done = xSemaphoreCreateBinaryStatic(&handle->done_buffer);
    const esp_timer_create_args_t config = {
        .callback = claw_lua_hw_timer_dispatch, .arg = handle,
        .dispatch_method = ESP_TIMER_TASK, .name = "lua_hw_op",
    };
    esp_err_t err = esp_timer_create(&config, &handle->timer);
    if (err != ESP_OK) {
        vSemaphoreDelete(handle->done);
        pthread_mutex_destroy(&handle->lock);
        free(handle);
        return err;
    }
    *out = handle;
    return ESP_OK;
}

void claw_lua_hw_dispatch_delete(claw_lua_hw_dispatch_handle_t handle)
{
    if (!handle) {
        return;
    }
    // Runtime deletion is allowed only after every VM and cleanup has exited.
    esp_timer_delete(handle->timer);
    vSemaphoreDelete(handle->done);
    pthread_mutex_destroy(&handle->lock);
    free(handle);
}

esp_err_t claw_lua_hw_timer_call(esp_err_t (*operation)(void *), void *arg)
{
    claw_lua_hw_dispatch_handle_t handle = claw_lua_runtime_hw_dispatch(claw_lua_current_runtime());
    if (!operation || !handle) {
        return ESP_ERR_INVALID_STATE;
    }
    if (pthread_mutex_lock(&handle->lock)) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->operation = operation;
    handle->arg = arg;
    esp_err_t err = esp_timer_start_once(handle->timer, 1);
    if (err == ESP_OK) {
        xSemaphoreTake(handle->done, portMAX_DELAY);
        err = handle->result;
    }
    handle->arg = NULL;
    pthread_mutex_unlock(&handle->lock);
    return err;
}
