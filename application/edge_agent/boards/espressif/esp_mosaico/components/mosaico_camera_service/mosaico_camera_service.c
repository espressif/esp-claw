/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mosaico_camera_service.h"

#include <stdbool.h>
#include <stdlib.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mosaico_module_camera.h"
#include "mosaico_module_mgr.h"

#define CAMERA_SLOT MOSAICO_MODULE_MGR_SLOT_LEFT

static const char *TAG = "mosaico_camera";

struct mosaico_camera_service_t {
    SemaphoreHandle_t lock;  /* Serializes activation between create and module events. */
    mosaico_camera_handle_t camera;
    mosaico_module_subscription_t subscription;
    bool subscribed;
    bool activation_failed;  /* Blocks retries until the module is removed. */
};

static bool is_free_camera(const mosaico_module_mgr_info_t *info)
{
    return info->presence == MOSAICO_MODULE_PRESENCE_PRESENT && info->descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID &&
           info->owner_state == MOSAICO_MODULE_OWNER_FREE && info->eeprom.board_type == MOSAICO_BOARD_TYPE_CAMERA;
}

static esp_err_t create_camera(mosaico_camera_handle_t *ret_camera)
{
    mosaico_camera_config_t config = MOSAICO_CAMERA_DEFAULT_CONFIG();
    config.slot = CAMERA_SLOT;
    ESP_RETURN_ON_ERROR(mosaico_camera_new(&config, ret_camera), TAG, "register camera failed");

    /* V4L2 consumers open the device directly and bypass the BSP open path that wakes the sensor. */
    esp_err_t err = mosaico_camera_set_power_down(*ret_camera, false);
    return err == ESP_ERR_NOT_SUPPORTED ? ESP_OK : err;
}

/* Caller holds handle->lock. */
static void activate_camera_locked(mosaico_camera_service_handle_t handle)
{
    mosaico_camera_handle_t camera = NULL;
    esp_err_t err = create_camera(&camera);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Activate camera failed: %s", esp_err_to_name(err));
        handle->activation_failed = true;
        if (camera != NULL) {
            esp_err_t del_err = mosaico_camera_del(camera);
            if (del_err == ESP_OK) {
                camera = NULL;
            } else {
                ESP_LOGE(TAG, "Camera cleanup failed; retained for delete: %s", esp_err_to_name(del_err));
            }
        }
    }
    handle->camera = camera;
}

/* Caller holds handle->lock. */
static void update_slot_locked(mosaico_camera_service_handle_t handle, const mosaico_module_mgr_info_t *info)
{
    if (info->presence == MOSAICO_MODULE_PRESENCE_ABSENT) {
        handle->activation_failed = false;
    } else if (handle->camera == NULL && !handle->activation_failed && is_free_camera(info)) {
        activate_camera_locked(handle);
    }
}

static void module_event(const mosaico_module_mgr_event_t *event, void *user_data)
{
    mosaico_camera_service_handle_t handle = user_data;
    if (event->info.slot != CAMERA_SLOT) {
        return;
    }

    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if ((event->changes & MOSAICO_MODULE_CHANGE_PRESENCE) && event->info.presence == MOSAICO_MODULE_PRESENCE_ABSENT &&
            handle->camera != NULL) {
        ESP_LOGW(TAG, "Camera removed; restart is required before another camera can be activated");
    }
    update_slot_locked(handle, &event->info);
    xSemaphoreGive(handle->lock);
}

esp_err_t mosaico_camera_service_create(mosaico_camera_service_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(ret_handle, ESP_ERR_INVALID_ARG, TAG, "service output is null");
    *ret_handle = NULL;

    mosaico_camera_service_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "allocate service failed");

    esp_err_t err = ESP_ERR_NO_MEM;
    handle->lock = xSemaphoreCreateMutex();
    if (handle->lock != NULL) {
        err = mosaico_module_mgr_init(NULL);
    }
    if (err == ESP_OK) {
        err = mosaico_module_mgr_subscribe(module_event, handle, &handle->subscription);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Create camera service failed: %s", esp_err_to_name(err));
        if (handle->lock != NULL) {
            vSemaphoreDelete(handle->lock);
        }
        free(handle);
        return err;
    }
    handle->subscribed = true;

    /* The manager does not replay existing state, so pick up a camera inserted before subscribing. */
    mosaico_module_mgr_info_t info = {0};
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if (mosaico_module_mgr_get_info(CAMERA_SLOT, &info) == ESP_OK) {
        update_slot_locked(handle, &info);
    }
    xSemaphoreGive(handle->lock);

    *ret_handle = handle;
    return ESP_OK;
}

esp_err_t mosaico_camera_service_delete(mosaico_camera_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "service is null");

    /* Unsubscribe waits for an in-flight callback, so no lock is needed afterwards. */
    if (handle->subscribed) {
        ESP_RETURN_ON_ERROR(mosaico_module_mgr_unsubscribe(&handle->subscription), TAG, "unsubscribe failed");
        handle->subscribed = false;
    }
    if (handle->camera != NULL) {
        ESP_RETURN_ON_ERROR(mosaico_camera_del(handle->camera), TAG, "delete camera failed");
        handle->camera = NULL;
    }
    vSemaphoreDelete(handle->lock);
    free(handle);
    return ESP_OK;
}
