#include "esp_timer.h"
/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "display_service.h"
#include "esp_check.h"
#include "esp_log.h"

EXT_RAM_BSS_ATTR system_ui_state_t s_ui;

static const char *SYSTEM_UI_DISPLAY_OWNER_NAME = "system_ui";
#define SYSTEM_UI_EVENT_TASK_STACK 6144
#define SYSTEM_UI_EVENT_TASK_PRIO 4
#if CONFIG_DISPLAY_SERVICE_PIN_TASKS_TO_CPU0
#define SYSTEM_UI_EVENT_TASK_CORE 0
#else
#define SYSTEM_UI_EVENT_TASK_CORE tskNO_AFFINITY
#endif

esp_err_t system_ui_callback_lock(void)
{
    if (s_ui.callback_mutex == NULL) {
        s_ui.callback_mutex = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_ui.callback_mutex != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create callback mutex failed");
    }
    ESP_RETURN_ON_FALSE(xSemaphoreTake(s_ui.callback_mutex, pdMS_TO_TICKS(1000)) == pdTRUE, ESP_ERR_TIMEOUT,
                        SYSTEM_UI_TAG, "callback mutex timeout");
    return ESP_OK;
}

void system_ui_callback_unlock(void)
{
    if (s_ui.callback_mutex != NULL) {
        xSemaphoreGive(s_ui.callback_mutex);
    }
}

esp_err_t system_ui_post_work_event(const system_ui_work_event_t *event, TickType_t wait_ticks)
{
    ESP_RETURN_ON_FALSE(event != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "work event missing");
    ESP_RETURN_ON_FALSE(s_ui.event_queue != NULL, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "event queue not ready");
    ESP_RETURN_ON_FALSE(xQueueSend(s_ui.event_queue, event, wait_ticks) == pdTRUE, ESP_ERR_TIMEOUT, SYSTEM_UI_TAG,
                        "event queue full");
    return ESP_OK;
}

static void system_ui_handle_network_status_event(const system_ui_work_event_t *event)
{
    if (system_ui_lock() != ESP_OK) {
        return;
    }
    if (s_ui.started && event->generation == s_ui.generation &&
            memcmp(&s_ui.network, &event->network_status, sizeof(s_ui.network)) != 0) {
        s_ui.network = event->network_status;
        system_ui_home_update_locked();
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
        system_ui_home_lobster_update_network_locked();
#endif
    }
    system_ui_unlock();
}

static void system_ui_handle_launcher_select_event(uint32_t generation)
{
    system_ui_launcher_select_cb_t cb = NULL;
    void *user_ctx = NULL;
    system_ui_launcher_request_t request;

    if (generation != s_ui.generation || system_ui_callback_lock() != ESP_OK) {
        return;
    }
    if (s_ui.launcher_request_pending) {
        cb = s_ui.launcher_select_cb;
        user_ctx = s_ui.launcher_select_user_ctx;
        request = s_ui.launcher_request;
        s_ui.launcher_request_pending = false;
    }
    system_ui_callback_unlock();

    if (cb != NULL) {
        const system_ui_launcher_item_t item = {
            .id = request.id,
            .title = request.title,
            .action = request.action,
            .args_json = request.args_json[0] ? request.args_json : NULL,
        };
        cb(&item, user_ctx);
    }
}

static void system_ui_event_task(void *arg)
{
    (void)arg;
    system_ui_work_event_t event = {0};

    while (xQueueReceive(s_ui.event_queue, &event, portMAX_DELAY) == pdTRUE) {
        if (event.type == SYSTEM_UI_WORK_EVENT_STOP || s_ui.event_task_stop) {
            break;
        }

        switch (event.type) {
        case SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT:
            system_ui_handle_launcher_select_event(event.generation);
            break;
        case SYSTEM_UI_WORK_EVENT_NETWORK_STATUS:
            system_ui_handle_network_status_event(&event);
            break;
        case SYSTEM_UI_WORK_EVENT_STOP:
        default:
            break;
        }
    }

    s_ui.event_task = NULL;
    vTaskDelete(NULL);
}

static esp_err_t system_ui_start_event_task(void)
{
    if (s_ui.event_queue == NULL) {
        s_ui.event_queue = xQueueCreate(SYSTEM_UI_EVENT_QUEUE_LEN, sizeof(system_ui_work_event_t));
        ESP_RETURN_ON_FALSE(s_ui.event_queue != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create event queue failed");
    }
    if (s_ui.event_task != NULL) {
        return ESP_OK;
    }

    s_ui.event_task_stop = false;
    TaskHandle_t task = NULL;
    BaseType_t ok = xTaskCreatePinnedToCore(system_ui_event_task, "ui_event", SYSTEM_UI_EVENT_TASK_STACK, NULL,
                                            SYSTEM_UI_EVENT_TASK_PRIO, &task, SYSTEM_UI_EVENT_TASK_CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create event task failed");
    s_ui.event_task = task;
    return ESP_OK;
}

static void system_ui_stop_event_task(void)
{
    TaskHandle_t task = s_ui.event_task;

    if (task != NULL && s_ui.event_queue != NULL) {
        system_ui_work_event_t event = {
            .type = SYSTEM_UI_WORK_EVENT_STOP,
            .generation = s_ui.generation,
        };
        s_ui.event_task_stop = true;
        (void)xQueueSend(s_ui.event_queue, &event, 0);

        TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(SYSTEM_UI_STOP_TIMEOUT_MS);
        while (s_ui.event_task != NULL && xTaskGetTickCount() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        if (s_ui.event_task != NULL) {
            vTaskDelete(s_ui.event_task);
            s_ui.event_task = NULL;
        }
    }

    if (s_ui.event_queue != NULL) {
        vQueueDelete(s_ui.event_queue);
        s_ui.event_queue = NULL;
    }
    s_ui.event_task_stop = false;
}

static void system_ui_state_observer_cb(display_service_state_event_t event, void *user_ctx)
{
    bool reload_home = false;

    (void)user_ctx;

    if (!s_ui.started) {
        return;
    }

    if (system_ui_lock() != ESP_OK) {
        return;
    }

    if (s_ui.home_reload_pending && (event == DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_EXITED ||
                                     event == DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_EXITED)) {
        s_ui.home_reload_pending = false;
        reload_home = true;
    } else {
        system_ui_home_sync_visibility_locked();
    }

    system_ui_unlock();
    if (reload_home) {
        esp_err_t err = system_ui_reload_home();
        if (err != ESP_OK) {
            ESP_LOGE(SYSTEM_UI_TAG, "deferred home reload failed: %s", esp_err_to_name(err));
        }
    }
}

static void system_ui_clear_callbacks_locked(void)
{
    if (system_ui_callback_lock() != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "clear callbacks skipped: callback lock failed");
        return;
    }
    s_ui.launcher_select_cb = NULL;
    s_ui.launcher_select_user_ctx = NULL;
    s_ui.launcher_request_pending = false;
    system_ui_callback_unlock();
}

static void system_ui_delete_ui_locked(void)
{
    s_ui.started = false;
    s_ui.home_reload_pending = false;
    display_service_set_default_screen_locked(NULL);
    system_ui_delete_home_locked();
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
    s_ui.get_agent_activity = NULL;
    s_ui.agent_activity_ctx = NULL;
#endif
    system_ui_destroy_font_locked();
    system_ui_clear_callbacks_locked();
}

esp_err_t system_ui_start(const system_ui_config_t *config)
{
    esp_err_t ret;
    display_service_session_config_t display_session_config = {
        .owner_name = SYSTEM_UI_DISPLAY_OWNER_NAME,
        .mode = DISPLAY_SERVICE_MODE_SHARED_LVGL,
        .display_config =
        {
            .buffer_lines = config ? config->buffer_lines : 0,
            .tick_ms = config ? config->tick_ms : 0,
            .task_period_ms = config ? config->task_period_ms : 0,
        },
    };

    if (s_ui.started) {
        return ESP_OK;
    }

    s_ui.generation++;
    ESP_RETURN_ON_ERROR(system_ui_callback_lock(), SYSTEM_UI_TAG, "init callback mutex failed");
    system_ui_callback_unlock();
    ESP_RETURN_ON_ERROR(display_service_open(&display_session_config, &s_ui.display_session), SYSTEM_UI_TAG,
                        "open display session failed");
    lv_display_t *display = display_service_session_display(s_ui.display_session);
    ESP_GOTO_ON_FALSE(display != NULL, ESP_ERR_INVALID_STATE, fail, SYSTEM_UI_TAG,
                      "display service LVGL display is NULL");
    s_ui.width = (uint32_t)lv_display_get_horizontal_resolution(display);
    s_ui.height = (uint32_t)lv_display_get_vertical_resolution(display);
    ESP_GOTO_ON_FALSE(s_ui.width > 0 && s_ui.height > 0, ESP_ERR_INVALID_STATE, fail, SYSTEM_UI_TAG,
                      "display resolution is invalid");
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
    display_service_info_t info;
    s_ui.touch_available = display_service_session_get_info(s_ui.display_session, &info) == ESP_OK && info.touch_available;
#endif
    ESP_GOTO_ON_ERROR(system_ui_start_event_task(), fail, SYSTEM_UI_TAG, "start event task failed");
    ESP_GOTO_ON_ERROR(display_service_set_state_observer(system_ui_state_observer_cb, NULL), fail, SYSTEM_UI_TAG,
                      "set state observer failed");
    ESP_GOTO_ON_ERROR(system_ui_vibration_init(), fail, SYSTEM_UI_TAG, "init vibration failed");

    ESP_GOTO_ON_ERROR(system_ui_lock(), fail, SYSTEM_UI_TAG, "lock failed");
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
    s_ui.get_agent_activity = config ? config->get_agent_activity : NULL;
    s_ui.agent_activity_ctx = config ? config->agent_activity_ctx : NULL;
#endif
    system_ui_create_font_locked(config && config->font_path ? config->font_path : SYSTEM_UI_DEFAULT_FONT_PATH,
                                 config ? config->font_size : SYSTEM_UI_DEFAULT_FONT_SIZE);
    ret = system_ui_create_home_locked();
    if (ret == ESP_OK) {
        display_service_set_default_screen_locked(s_ui.home_screen);
    }
    s_ui.started = ret == ESP_OK;
    if (s_ui.started) {
        system_ui_home_sync_visibility_locked();
    }
    system_ui_unlock();
    ESP_GOTO_ON_ERROR(ret, fail, SYSTEM_UI_TAG, "create UI failed");

    return ESP_OK;

fail:
    system_ui_stop();
    return ret;
}

static esp_err_t system_ui_teardown(void)
{
    s_ui.generation++;
    system_ui_stop_event_task();

    if (display_service_is_started()) {
        // The LVGL timer borrows application state until it is deleted under this lock.
        ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock for UI teardown failed");
        system_ui_delete_ui_locked();
        system_ui_unlock();
    } else {
        s_ui.started = false;
    }
    (void)display_service_set_state_observer(NULL, NULL);
    system_ui_vibration_deinit();
    if (s_ui.display_session != NULL) {
        (void)display_service_close(s_ui.display_session);
        s_ui.display_session = NULL;
    }
    return ESP_OK;
}

esp_err_t system_ui_quiesce(uint32_t timeout_ms)
{
    s_ui.event_task_stop = true;
    if (s_ui.event_task && s_ui.event_queue) {
        system_ui_work_event_t event = {.type = SYSTEM_UI_WORK_EVENT_STOP, .generation = s_ui.generation};
        (void)xQueueSend(s_ui.event_queue, &event, 0);
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (s_ui.event_task) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(1) ? pdMS_TO_TICKS(1) : 1);
    }
    return system_ui_teardown();
}

void system_ui_stop(void)
{
    (void)system_ui_teardown();
}

bool system_ui_is_started(void)
{
    bool started = false;

    if (!display_service_is_started()) {
        return false;
    }
    if (system_ui_lock() == ESP_OK) {
        started = s_ui.started;
        system_ui_unlock();
    }
    return started;
}

esp_err_t system_ui_set_callbacks(const system_ui_callbacks_t *callbacks, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(callbacks != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "system UI callbacks missing");
    ESP_RETURN_ON_ERROR(system_ui_launcher_set_select_callback(callbacks->on_launcher_select, user_ctx), SYSTEM_UI_TAG,
                        "set launcher callback failed");
    return ESP_OK;
}

esp_err_t system_ui_update_network(const system_ui_network_state_t *state)
{
    ESP_RETURN_ON_FALSE(state != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "network state missing");
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");

    /* Let the UI event task take the LVGL lock and copy borrowed strings before queuing. */
    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_NETWORK_STATUS,
        .generation = s_ui.generation,
    };
    system_ui_network_snapshot_t *network = &event.network_status;
    network->sta_connected = state->sta_connected;
    network->ap_credentials_available = state->ap_password != NULL;
    strlcpy(network->sta_ssid, state->sta_ssid ? state->sta_ssid : "", sizeof(network->sta_ssid));
    strlcpy(network->sta_ip, state->sta_ip ? state->sta_ip : "", sizeof(network->sta_ip));
    strlcpy(network->ap_ssid, state->ap_ssid ? state->ap_ssid : "", sizeof(network->ap_ssid));
    strlcpy(network->ap_ip, state->ap_ip ? state->ap_ip : "", sizeof(network->ap_ip));
    strlcpy(network->ap_password, state->ap_password ? state->ap_password : "", sizeof(network->ap_password));
    return system_ui_post_work_event(&event, pdMS_TO_TICKS(100));
}

esp_err_t system_ui_lock(void)
{
    return display_service_lock();
}

void system_ui_unlock(void)
{
    display_service_unlock();
}

void system_ui_load_screen_locked(lv_obj_t *screen)
{
    if (!screen) {
        return;
    }
    if (display_service_has_exclusive_session()) {
        return;
    }
    lv_screen_load(screen);
}
