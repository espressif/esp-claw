/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "display_service.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "font_assets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "home_screen.h"
#include "vibration_feedback.h"

static const char *SYSTEM_UI_DISPLAY_OWNER_NAME = "system_ui";
#define SYSTEM_UI_EVENT_TASK_STACK 6144
#define SYSTEM_UI_EVENT_TASK_PRIO 4
#if CONFIG_DISPLAY_SERVICE_PIN_TASKS_TO_CPU0
#define SYSTEM_UI_EVENT_TASK_CORE 0
#else
#define SYSTEM_UI_EVENT_TASK_CORE tskNO_AFFINITY
#endif

typedef enum {
    SYSTEM_UI_WORK_EVENT_STOP = 0,
    SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT,
    SYSTEM_UI_WORK_EVENT_LAUNCHER_REMOVE,
    SYSTEM_UI_WORK_EVENT_NETWORK_STATUS,
    SYSTEM_UI_WORK_EVENT_NEXT_THEME,
} system_ui_work_event_type_t;

typedef struct {
    char id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
    char action[SYSTEM_UI_PATH_MAX];
    char args_json[SYSTEM_UI_LAUNCHER_ARGS_LEN];
} system_ui_launcher_request_t;

typedef enum {
    SYSTEM_UI_SCENE_UNPROBED = 0,
    SYSTEM_UI_SCENE_CLOCK_ONLY,
    SYSTEM_UI_SCENE_ENABLED,
} system_ui_scene_state_t;

typedef struct {
    char id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
} system_ui_launcher_remove_request_t;

/* Kept small: work events are built on caller stacks, including the system event task. */
typedef struct {
    system_ui_work_event_type_t type;
    uint32_t generation;
    union {
        system_ui_network_snapshot_t network_status;
        system_ui_launcher_remove_request_t launcher_remove;
    };
} system_ui_work_event_t;

struct system_ui_theme_change {
    system_ui_home_theme_t theme;
    uint32_t generation;
};

typedef struct {
    system_ui_fonts_t fonts;
    system_ui_home_t home;
    _Atomic uint8_t scene_state;
    system_ui_theme_request_cb_t request_theme;
    void *theme_ctx;
    system_ui_launcher_select_cb_t launcher_select_cb;
    system_ui_launcher_remove_cb_t launcher_remove_cb;
    void *launcher_select_user_ctx;
    /* Latest launcher tap, guarded by callback_mutex; a newer tap replaces an unhandled one. */
    system_ui_launcher_request_t launcher_request;
    bool launcher_request_pending;
    SemaphoreHandle_t callback_mutex;
    QueueHandle_t event_queue;
    _Atomic(TaskHandle_t) event_task;
    display_service_session_handle_t display_session;
    _Atomic(uint32_t) generation;
    atomic_bool started;
    atomic_bool event_task_stop;
    atomic_uint event_senders;
    bool home_reload_pending;
    char configured_theme_id[SYSTEM_UI_THEME_ID_CAPACITY];
} system_ui_runtime_t;

static EXT_RAM_BSS_ATTR system_ui_runtime_t s_runtime;

static esp_err_t callback_lock(void)
{
    if (s_runtime.callback_mutex == NULL) {
        s_runtime.callback_mutex = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_runtime.callback_mutex != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create callback mutex failed");
    }
    ESP_RETURN_ON_FALSE(xSemaphoreTake(s_runtime.callback_mutex, pdMS_TO_TICKS(1000)) == pdTRUE, ESP_ERR_TIMEOUT,
                        SYSTEM_UI_TAG, "callback mutex timeout");
    return ESP_OK;
}

static void callback_unlock(void)
{
    if (s_runtime.callback_mutex != NULL) {
        xSemaphoreGive(s_runtime.callback_mutex);
    }
}

static esp_err_t post_work_event(const system_ui_work_event_t *event, TickType_t wait_ticks)
{
    ESP_RETURN_ON_FALSE(event != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "work event missing");
    // Pin the queue before checking admission. Shutdown waits for both senders and the consumer.
    atomic_fetch_add(&s_runtime.event_senders, 1);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (!s_runtime.event_task_stop && s_runtime.started && event->generation == s_runtime.generation && s_runtime.event_queue) {
        err = xQueueSend(s_runtime.event_queue, event, wait_ticks) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
    }
    atomic_fetch_sub(&s_runtime.event_senders, 1);
    return err;
}

static void on_next_theme_gesture(void *ctx)
{
    (void)ctx;
    if (!s_runtime.request_theme) {
        return;
    }
    const system_ui_work_event_t work = {
        .type = SYSTEM_UI_WORK_EVENT_NEXT_THEME,
        .generation = s_runtime.generation,
    };
    (void)post_work_event(&work, 0);
}

static void on_launcher_tap(const system_ui_launcher_app_t *app, void *ctx)
{
    (void)ctx;
    if (!app || callback_lock() != ESP_OK) {
        return;
    }
    system_ui_launcher_request_t *request = &s_runtime.launcher_request;
    strlcpy(request->id, app->id, sizeof(request->id));
    strlcpy(request->title, app->title, sizeof(request->title));
    strlcpy(request->action, app->action, sizeof(request->action));
    strlcpy(request->args_json, app->args_json, sizeof(request->args_json));
    s_runtime.launcher_request_pending = true;
    callback_unlock();

    const system_ui_work_event_t work = {
        .type = SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT,
        .generation = s_runtime.generation,
    };
    (void)post_work_event(&work, 0);
}

static void on_launcher_remove(const system_ui_launcher_app_t *app, void *ctx)
{
    (void)ctx;
    if (!app || !app->removable) {
        return;
    }
    system_ui_work_event_t work = {
        .type = SYSTEM_UI_WORK_EVENT_LAUNCHER_REMOVE,
        .generation = s_runtime.generation,
    };
    strlcpy(work.launcher_remove.id, app->id, sizeof(work.launcher_remove.id));
    strlcpy(work.launcher_remove.title, app->title, sizeof(work.launcher_remove.title));
    esp_err_t err = post_work_event(&work, 0);
    if (err != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "enqueue launcher remove failed: app=%s err=%s", app->id, esp_err_to_name(err));
    }
}

static void handle_network_status_event(const system_ui_work_event_t *event)
{
    if (system_ui_lock() != ESP_OK) {
        return;
    }
    if (s_runtime.started && event->generation == s_runtime.generation) {
        system_ui_home_set_network_locked(&s_runtime.home, &event->network_status);
    }
    system_ui_unlock();
}

static void handle_launcher_select_event(uint32_t generation)
{
    system_ui_launcher_select_cb_t cb = NULL;
    void *user_ctx = NULL;
    system_ui_launcher_request_t request;

    if (generation != s_runtime.generation || callback_lock() != ESP_OK) {
        return;
    }
    if (s_runtime.launcher_request_pending) {
        cb = s_runtime.launcher_select_cb;
        user_ctx = s_runtime.launcher_select_user_ctx;
        request = s_runtime.launcher_request;
        s_runtime.launcher_request_pending = false;
    }
    callback_unlock();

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

static void handle_launcher_remove_event(const system_ui_work_event_t *event)
{
    system_ui_launcher_remove_cb_t cb = NULL;
    void *user_ctx = NULL;

    if (!event || event->generation != s_runtime.generation || callback_lock() != ESP_OK) {
        return;
    }
    cb = s_runtime.launcher_remove_cb;
    user_ctx = s_runtime.launcher_select_user_ctx;
    callback_unlock();

    if (cb != NULL) {
        const system_ui_launcher_item_t item = {
            .id = event->launcher_remove.id,
            .title = event->launcher_remove.title,
        };
        cb(&item, user_ctx);
    }
}

static void handle_next_theme(uint32_t generation)
{
    // Directory and manifest I/O must not stall LVGL input processing.
    system_ui_theme_info_t *themes = NULL;
    size_t count = 0;
    esp_err_t err = system_ui_list_themes(&themes, &count);
    if (err != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "Theme scan failed: %s", esp_err_to_name(err));
        return;
    }
    // Never save a temporary clock-only fallback as the user's next theme.
    if (count < 2 || system_ui_lock() != ESP_OK) {
        free(themes);
        themes = NULL;
        return;
    }
    system_ui_theme_request_cb_t request = s_runtime.request_theme;
    void *ctx = s_runtime.theme_ctx;
    size_t next = 0;
    if (s_runtime.started && generation == s_runtime.generation && !s_runtime.event_task_stop &&
            request && system_ui_home_can_cycle_theme_locked(&s_runtime.home)) {
        // A corrupt image must not trap the user on the preceding theme.
        const char *cursor = s_runtime.home.theme_cursor[0]
                             ? s_runtime.home.theme_cursor
                             : system_ui_home_theme_info(&s_runtime.home.theme)->id;
        for (size_t i = 0; i < count; ++i) {
            if (!strcmp(cursor, themes[i].id)) {
                next = (i + 1) % count;
                break;
            }
        }
        strlcpy(s_runtime.home.theme_cursor, themes[next].id, sizeof(s_runtime.home.theme_cursor));
    } else {
        request = NULL;
    }
    system_ui_unlock();
    if (request) {
        err = request(themes[next].id, ctx);
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "Theme request failed: %s", esp_err_to_name(err));
        }
    }
    free(themes);
    themes = NULL;
}

static void event_task(void *arg)
{
    (void)arg;
    system_ui_work_event_t event = {0};

    while (xQueueReceive(s_runtime.event_queue, &event, portMAX_DELAY) == pdTRUE) {
        if (event.type == SYSTEM_UI_WORK_EVENT_STOP || s_runtime.event_task_stop) {
            break;
        }
        switch (event.type) {
        case SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT:
            handle_launcher_select_event(event.generation);
            break;
        case SYSTEM_UI_WORK_EVENT_LAUNCHER_REMOVE:
            handle_launcher_remove_event(&event);
            break;
        case SYSTEM_UI_WORK_EVENT_NETWORK_STATUS:
            handle_network_status_event(&event);
            break;
        case SYSTEM_UI_WORK_EVENT_NEXT_THEME:
            handle_next_theme(event.generation);
            break;
        case SYSTEM_UI_WORK_EVENT_STOP:
        default:
            break;
        }
    }

    s_runtime.event_task = NULL;
    vTaskDelete(NULL);
}

static esp_err_t start_event_task(void)
{
    if (s_runtime.event_queue == NULL) {
        s_runtime.event_queue = xQueueCreate(SYSTEM_UI_EVENT_QUEUE_LEN, sizeof(system_ui_work_event_t));
        ESP_RETURN_ON_FALSE(s_runtime.event_queue != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create event queue failed");
    }
    if (s_runtime.event_task != NULL) {
        return ESP_OK;
    }
    s_runtime.event_task_stop = false;
    TaskHandle_t task = NULL;
    BaseType_t ok = xTaskCreatePinnedToCore(event_task, "ui_event", SYSTEM_UI_EVENT_TASK_STACK, NULL,
                                            SYSTEM_UI_EVENT_TASK_PRIO, &task, SYSTEM_UI_EVENT_TASK_CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create event task failed");
    s_runtime.event_task = task;
    return ESP_OK;
}

static void state_observer_cb(display_service_state_event_t event, void *user_ctx)
{
    bool reload_home = false;
    char sync_theme_id[SYSTEM_UI_THEME_ID_CAPACITY] = {0};
    (void)user_ctx;

    if (!s_runtime.started || system_ui_lock() != ESP_OK) {
        return;
    }
    if (!s_runtime.started) {
        system_ui_unlock();
        return;
    }
    if (event == DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_EXITED ||
            event == DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_EXITED) {
        const char *rendered_id = system_ui_home_theme_info(&s_runtime.home.theme)->id;
        reload_home = s_runtime.home_reload_pending;
        s_runtime.home_reload_pending = false;
        if (s_runtime.configured_theme_id[0] != '\0' && strcmp(s_runtime.configured_theme_id, rendered_id) != 0) {
            strlcpy(sync_theme_id, s_runtime.configured_theme_id, sizeof(sync_theme_id));
        } else if (!reload_home) {
            system_ui_home_sync_visibility_locked(&s_runtime.home);
        }
    } else {
        system_ui_home_sync_visibility_locked(&s_runtime.home);
    }
    system_ui_unlock();
    if (sync_theme_id[0] != '\0') {
        esp_err_t err = system_ui_set_home_theme(sync_theme_id);
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "on-resume theme sync failed (%s): %s", sync_theme_id, esp_err_to_name(err));
            reload_home = true;
        } else if (!reload_home && system_ui_lock() == ESP_OK) {
            if (s_runtime.started) {
                system_ui_home_sync_visibility_locked(&s_runtime.home);
            }
            system_ui_unlock();
        }
    }
    if (reload_home) {
        esp_err_t err = system_ui_reload_home();
        if (err != ESP_OK) {
            ESP_LOGE(SYSTEM_UI_TAG, "deferred home reload failed: %s", esp_err_to_name(err));
        }
    }
}

static void clear_callbacks_locked(void)
{
    if (callback_lock() != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "clear callbacks skipped: callback lock failed");
        return;
    }
    s_runtime.launcher_select_cb = NULL;
    s_runtime.launcher_remove_cb = NULL;
    s_runtime.launcher_select_user_ctx = NULL;
    s_runtime.launcher_request_pending = false;
    callback_unlock();
}

static void delete_ui_locked(void)
{
    s_runtime.started = false;
    atomic_store(&s_runtime.scene_state, SYSTEM_UI_SCENE_UNPROBED);
    s_runtime.home.active = false;
    s_runtime.home_reload_pending = false;
    s_runtime.configured_theme_id[0] = '\0';
    display_service_set_default_screen_locked(NULL);
    system_ui_home_delete_locked(&s_runtime.home);
    system_ui_home_theme_release(&s_runtime.home.theme);
    s_runtime.home.hooks = (system_ui_home_hooks_t) {
        0
    };
    s_runtime.request_theme = NULL;
    s_runtime.theme_ctx = NULL;
    system_ui_fonts_deinit_locked(&s_runtime.fonts);
    clear_callbacks_locked();
}

bool system_ui_runtime_scene_supported(void)
{
    uint8_t state = atomic_load(&s_runtime.scene_state);
    if (state == SYSTEM_UI_SCENE_UNPROBED) {
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
        return true;
#else
        return false;
#endif
    }
    return state == SYSTEM_UI_SCENE_ENABLED;
}

esp_err_t system_ui_runtime_list_theme_capability(bool *out_scene_supported)
{
    if (!out_scene_supported) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    *out_scene_supported = s_runtime.started && atomic_load(&s_runtime.scene_state) == SYSTEM_UI_SCENE_ENABLED;
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_runtime_snapshot_for_settings(system_ui_settings_snapshot_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!s_runtime.started || s_runtime.event_task_stop) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    out->scene_supported = atomic_load(&s_runtime.scene_state) == SYSTEM_UI_SCENE_ENABLED;
    out->generation = s_runtime.generation;
    out->theme_error = system_ui_home_theme_error(&s_runtime.home);
    strlcpy(out->current_theme_id, system_ui_home_theme_info(&s_runtime.home.theme)->id, sizeof(out->current_theme_id));
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_runtime_apply_settings(uint32_t generation, system_ui_theme_change_handle_t theme,
                                           const char *target_theme_id, system_ui_language_t language)
{
    bool sync_now = false;
    char sync_id[SYSTEM_UI_THEME_ID_CAPACITY] = {0};
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!s_runtime.started || s_runtime.event_task_stop || generation != s_runtime.generation) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        if (theme) {
            err = system_ui_home_commit_theme_locked(&s_runtime.home, &theme->theme);
        }
        if (err == ESP_OK) {
            if (target_theme_id && target_theme_id[0] != '\0') {
                strlcpy(s_runtime.configured_theme_id, target_theme_id, sizeof(s_runtime.configured_theme_id));
            }
            system_ui_home_apply_language_locked(&s_runtime.home, language);
            // Catch the race where an exclusive session exited between prepare and finish.
            if (!theme && s_runtime.configured_theme_id[0] != '\0' && !display_service_has_exclusive_session()) {
                const char *rendered_id = system_ui_home_theme_info(&s_runtime.home.theme)->id;
                if (strcmp(s_runtime.configured_theme_id, rendered_id) != 0) {
                    strlcpy(sync_id, s_runtime.configured_theme_id, sizeof(sync_id));
                    sync_now = true;
                }
            }
        }
    }
    system_ui_unlock();
    if (sync_now) {
        esp_err_t sync_err = system_ui_set_home_theme(sync_id);
        if (sync_err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "catch-up theme sync failed (%s): %s", sync_id, esp_err_to_name(sync_err));
        }
    }
    return err;
}

esp_err_t system_ui_start(const system_ui_config_t *config)
{
    esp_err_t ret;
    display_service_session_config_t display_session_config = {
        .owner_name = SYSTEM_UI_DISPLAY_OWNER_NAME,
        .mode = DISPLAY_SERVICE_MODE_SHARED_LVGL,
        .display_config = {
            .buffer_lines = config ? config->buffer_lines : 0,
            .tick_ms = config ? config->tick_ms : 0,
            .task_period_ms = config ? config->task_period_ms : 0,
        },
    };

    if (s_runtime.started) {
        return s_runtime.event_task_stop ? ESP_ERR_INVALID_STATE : ESP_OK;
    }
    if (s_runtime.event_task != NULL || s_runtime.display_session != NULL || atomic_load(&s_runtime.event_senders) != 0) {
        return ESP_ERR_INVALID_STATE;
    }

    system_ui_home_theme_t theme = {0};
    s_runtime.generation++;
    ESP_RETURN_ON_ERROR(callback_lock(), SYSTEM_UI_TAG, "init callback mutex failed");
    callback_unlock();
    ESP_RETURN_ON_ERROR(display_service_open(&display_session_config, &s_runtime.display_session), SYSTEM_UI_TAG,
                        "open display session failed");
    lv_display_t *display = display_service_session_display(s_runtime.display_session);
    ESP_GOTO_ON_FALSE(display != NULL, ESP_ERR_INVALID_STATE, fail, SYSTEM_UI_TAG,
                      "display service LVGL display is NULL");
    uint32_t width = (uint32_t)lv_display_get_horizontal_resolution(display);
    uint32_t height = (uint32_t)lv_display_get_vertical_resolution(display);
    ESP_GOTO_ON_FALSE(width > 0 && height > 0, ESP_ERR_INVALID_STATE, fail, SYSTEM_UI_TAG,
                      "display resolution is invalid");
    display_service_info_t info;
    bool touch_available = display_service_session_get_info(s_runtime.display_session, &info) == ESP_OK && info.touch_available;
    ESP_GOTO_ON_ERROR(start_event_task(), fail, SYSTEM_UI_TAG, "start event task failed");
    ESP_GOTO_ON_ERROR(display_service_set_state_observer(state_observer_cb, NULL), fail, SYSTEM_UI_TAG,
                      "set state observer failed");
    ESP_GOTO_ON_ERROR(system_ui_vibration_init(), fail, SYSTEM_UI_TAG, "init vibration failed");

    bool scenes = system_ui_home_supports_scenes(width, height);
    atomic_store(&s_runtime.scene_state, scenes ? SYSTEM_UI_SCENE_ENABLED : SYSTEM_UI_SCENE_CLOCK_ONLY);
    if (scenes) {
        system_ui_home_theme_init_classic(&theme);
    } else {
        system_ui_home_theme_init_clock(&theme);
    }

    esp_err_t package_error = config ? config->home_theme_read_error : ESP_OK;
    if (package_error == ESP_OK) {
        const char *initial_theme_id = NULL;
        package_error = system_ui_resolve_theme_id(config ? config->home_theme_id : NULL, scenes, &initial_theme_id);
        if (initial_theme_id) {
            strlcpy(s_runtime.configured_theme_id, initial_theme_id, sizeof(s_runtime.configured_theme_id));
        }
        if (package_error == ESP_OK) {
            package_error = system_ui_home_theme_load(initial_theme_id, width, height, &theme);
        }
        if (package_error != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "Theme unavailable, using fallback: %s", esp_err_to_name(package_error));
            if (scenes) {
                system_ui_home_theme_init_classic(&theme);
            } else {
                system_ui_home_theme_init_clock(&theme);
            }
        }
    }

    ESP_GOTO_ON_ERROR(system_ui_lock(), fail, SYSTEM_UI_TAG, "lock failed");
    s_runtime.home = (system_ui_home_t) {
        .theme = theme,
        .package_error = package_error,
        .language = config ? config->language : SYSTEM_UI_LANGUAGE_EN,
        .width = width,
        .height = height,
        .touch_available = touch_available,
        .hooks = {
            .fonts = &s_runtime.fonts,
            .on_next_theme = on_next_theme_gesture,
            .on_launcher_tap = on_launcher_tap,
            .on_launcher_remove = NULL,
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
            .get_agent_activity = config ? config->get_agent_activity : NULL,
            .agent_activity_ctx = config ? config->agent_activity_ctx : NULL,
#endif
        },
    };
    atomic_store(&s_runtime.home.theme_error, package_error);
    theme = (system_ui_home_theme_t) {
        0
    };
    s_runtime.request_theme = scenes && config ? config->request_theme : NULL;
    s_runtime.theme_ctx = config ? config->theme_ctx : NULL;

    system_ui_fonts_init_locked(&s_runtime.fonts, width, height,
                                config && config->font_path ? config->font_path : SYSTEM_UI_DEFAULT_FONT_PATH,
                                config ? config->font_size : SYSTEM_UI_DEFAULT_FONT_SIZE);
    ret = system_ui_home_create_locked(&s_runtime.home);
    if (ret == ESP_OK) {
        display_service_set_default_screen_locked(s_runtime.home.screen);
    }
    s_runtime.home.active = (ret == ESP_OK);
    s_runtime.started = (ret == ESP_OK);
    if (s_runtime.started) {
        system_ui_home_sync_visibility_locked(&s_runtime.home);
    }
    system_ui_unlock();
    ESP_GOTO_ON_ERROR(ret, fail, SYSTEM_UI_TAG, "create UI failed");
    return ESP_OK;

fail:
    system_ui_home_theme_release(&theme);
    system_ui_stop();
    return ret;
}

static esp_err_t system_ui_teardown(void)
{
    s_runtime.generation++;
    if (s_runtime.event_queue) {
        vQueueDelete(s_runtime.event_queue);
        s_runtime.event_queue = NULL;
    }

    if (display_service_is_started()) {
        // The LVGL timer borrows application state until it is deleted under this lock.
        ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock for UI teardown failed");
        delete_ui_locked();
        system_ui_unlock();
    } else {
        s_runtime.started = false;
        atomic_store(&s_runtime.scene_state, SYSTEM_UI_SCENE_UNPROBED);
        s_runtime.home_reload_pending = false;
        s_runtime.configured_theme_id[0] = '\0';
        s_runtime.request_theme = NULL;
        s_runtime.theme_ctx = NULL;
        system_ui_home_release_detached(&s_runtime.home);
        system_ui_fonts_release_detached(&s_runtime.fonts);
        clear_callbacks_locked();
    }
    (void)display_service_set_state_observer(NULL, NULL);
    system_ui_vibration_deinit();
    if (s_runtime.display_session != NULL) {
        (void)display_service_close(s_runtime.display_session);
        s_runtime.display_session = NULL;
    }
    s_runtime.event_task_stop = false;
    return ESP_OK;
}

esp_err_t system_ui_quiesce(uint32_t timeout_ms)
{
    s_runtime.event_task_stop = true;
    if (s_runtime.event_task && s_runtime.event_queue) {
        system_ui_work_event_t event = {.type = SYSTEM_UI_WORK_EVENT_STOP, .generation = s_runtime.generation};
        (void)xQueueSendToFront(s_runtime.event_queue, &event, 0);
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (s_runtime.event_task || atomic_load(&s_runtime.event_senders)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(1) ? pdMS_TO_TICKS(1) : 1);
    }
    return system_ui_teardown();
}

void system_ui_stop(void)
{
    // Never force-delete a worker that may still own filesystem or settings locks.
    esp_err_t err = system_ui_quiesce(SYSTEM_UI_STOP_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "UI shutdown incomplete: %s", esp_err_to_name(err));
    }
}

bool system_ui_is_started(void)
{
    bool started = false;
    if (!display_service_is_started()) {
        return false;
    }
    if (system_ui_lock() == ESP_OK) {
        started = s_runtime.started;
        system_ui_unlock();
    }
    return started;
}

esp_err_t system_ui_home_theme_status(void)
{
    return atomic_load(&s_runtime.started) ? system_ui_home_theme_error(&s_runtime.home) : ESP_ERR_INVALID_STATE;
}

esp_err_t system_ui_current_theme(system_ui_theme_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (s_runtime.started && s_runtime.home.clock_timer) {
        *out = *system_ui_home_theme_info(&s_runtime.home.theme);
    } else {
        err = ESP_ERR_INVALID_STATE;
    }
    system_ui_unlock();
    return err;
}

static bool theme_change_allowed_locked(void)
{
    return s_runtime.started && !s_runtime.event_task_stop &&
           s_runtime.home.clock_timer && !display_service_has_exclusive_session();
}

esp_err_t system_ui_prepare_home_theme(const char *theme_id, system_ui_theme_change_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!theme_change_allowed_locked()) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t generation = s_runtime.generation;
    uint32_t width = s_runtime.home.width;
    uint32_t height = s_runtime.home.height;
    system_ui_unlock();

    system_ui_theme_change_handle_t change = calloc(1, sizeof(*change));
    if (!change) {
        return ESP_ERR_NO_MEM;
    }
    change->generation = generation;
    err = system_ui_home_theme_load(theme_id, width, height, &change->theme);
    if (err != ESP_OK) {
        free(change);
        change = NULL;
        return err;
    }
    *out = change;
    return ESP_OK;
}

esp_err_t system_ui_finish_home_theme(system_ui_theme_change_handle_t change, bool apply)
{
    if (!change) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    if (apply) {
        err = system_ui_lock();
        if (err == ESP_OK) {
            if (!theme_change_allowed_locked() || change->generation != s_runtime.generation) {
                err = ESP_ERR_INVALID_STATE;
            } else {
                err = system_ui_home_commit_theme_locked(&s_runtime.home, &change->theme);
                if (err == ESP_OK) {
                    strlcpy(s_runtime.configured_theme_id, system_ui_home_theme_info(&s_runtime.home.theme)->id,
                            sizeof(s_runtime.configured_theme_id));
                }
            }
            system_ui_unlock();
        }
    }
    system_ui_home_theme_release(&change->theme);
    free(change);
    change = NULL;
    return err;
}

esp_err_t system_ui_set_home_theme(const char *theme_id)
{
    system_ui_theme_change_handle_t change = NULL;
    esp_err_t err = system_ui_prepare_home_theme(theme_id, &change);
    return err == ESP_OK ? system_ui_finish_home_theme(change, true) : err;
}

esp_err_t system_ui_set_network_card_open(bool open)
{
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    esp_err_t err = (s_runtime.started && s_runtime.home.screen != NULL) ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        system_ui_home_set_network_card_open_locked(&s_runtime.home, open);
    }
    system_ui_unlock();
    return err;
}

esp_err_t system_ui_set_language(system_ui_language_t language)
{
    if (language != SYSTEM_UI_LANGUAGE_EN && language != SYSTEM_UI_LANGUAGE_ZH_CN) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    esp_err_t err = s_runtime.started ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        system_ui_home_apply_language_locked(&s_runtime.home, language);
    }
    system_ui_unlock();
    return err;
}

esp_err_t system_ui_show_home(void)
{
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (!s_runtime.started || !s_runtime.home.screen || display_service_has_exclusive_session()) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    system_ui_launcher_menu_close_locked(&s_runtime.home.launcher_menu);
    if (s_runtime.home.tileview && s_runtime.home.home_tile) {
        lv_tileview_set_tile(s_runtime.home.tileview, s_runtime.home.home_tile, LV_ANIM_OFF);
    }
    system_ui_load_screen_locked(s_runtime.home.screen);
    system_ui_home_sync_visibility_locked(&s_runtime.home);
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_reload_home(void)
{
    ESP_RETURN_ON_FALSE(s_runtime.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (!s_runtime.started) {
        system_ui_unlock();
        ESP_LOGE(SYSTEM_UI_TAG, "runtime stopped before home reload");
        return ESP_ERR_INVALID_STATE;
    }
    if (display_service_has_exclusive_session()) {
        /* Keep the current default screen valid until the exclusive owner releases it. */
        s_runtime.home_reload_pending = true;
        system_ui_unlock();
        ESP_LOGI(SYSTEM_UI_TAG, "home reload deferred until exclusive display exits");
        return ESP_OK;
    }
    s_runtime.home_reload_pending = false;
    esp_err_t err = system_ui_home_reload_locked(&s_runtime.home);
    system_ui_unlock();
    return err;
}

esp_err_t system_ui_set_callbacks(const system_ui_callbacks_t *callbacks, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(callbacks != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "system UI callbacks missing");
    // Match system_ui_lock -> callback_lock order used by UI event handlers.
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (!s_runtime.started) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = callback_lock();
    if (err == ESP_OK) {
        s_runtime.launcher_select_cb = callbacks->on_launcher_select;
        s_runtime.launcher_remove_cb = callbacks->on_launcher_remove;
        s_runtime.launcher_select_user_ctx = user_ctx;
        s_runtime.home.hooks.on_launcher_remove = callbacks->on_launcher_remove ? on_launcher_remove : NULL;
        s_runtime.home.hooks.launcher_remove_ctx = NULL;
        callback_unlock();
    }
    system_ui_unlock();
    return err;
}

esp_err_t system_ui_update_network(const system_ui_network_state_t *state)
{
    ESP_RETURN_ON_FALSE(state != NULL, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "network state missing");
    ESP_RETURN_ON_FALSE(s_runtime.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");

    /* Let the UI event task take the LVGL lock and copy borrowed strings before queuing. */
    system_ui_work_event_t event = {
        .type = SYSTEM_UI_WORK_EVENT_NETWORK_STATUS,
        .generation = s_runtime.generation,
    };
    system_ui_network_snapshot_t *network = &event.network_status;
    network->sta_connected = state->sta_connected;
    network->ap_credentials_available = state->ap_password != NULL;
    strlcpy(network->sta_ssid, state->sta_ssid ? state->sta_ssid : "", sizeof(network->sta_ssid));
    strlcpy(network->sta_ip, state->sta_ip ? state->sta_ip : "", sizeof(network->sta_ip));
    strlcpy(network->ap_ssid, state->ap_ssid ? state->ap_ssid : "", sizeof(network->ap_ssid));
    strlcpy(network->ap_ip, state->ap_ip ? state->ap_ip : "", sizeof(network->ap_ip));
    strlcpy(network->ap_password, state->ap_password ? state->ap_password : "", sizeof(network->ap_password));
    return post_work_event(&event, pdMS_TO_TICKS(100));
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
    if (!screen || display_service_has_exclusive_session()) {
        return;
    }
    lv_screen_load(screen);
}
