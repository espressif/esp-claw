/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_service.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "devices/dev_display_lcd/dev_display_lcd.h"
#include "devices/dev_lcd_touch/dev_lcd_touch.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#if defined(CONFIG_DISPLAY_SERVICE_RAW_TE_SYNC) && CONFIG_DISPLAY_SERVICE_RAW_TE_SYNC && defined(CONFIG_DISPLAY_SERVICE_TE_GPIO) && CONFIG_DISPLAY_SERVICE_TE_GPIO >= 0
#define DISPLAY_SERVICE_RAW_TE_ENABLED 1
#include "display_service_raw_te.h"
#else
#define DISPLAY_SERVICE_RAW_TE_ENABLED 0
#endif

#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_YIELD || CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
#include "freertos/task.h"
#include "src/display/lv_display_private.h"
#endif

static const char *TAG = "display_service";

#ifdef CONFIG_DISPLAY_SERVICE_DEFAULT_BUFFER_LINES
#define DISPLAY_SERVICE_DEFAULT_BUFFER_LINES CONFIG_DISPLAY_SERVICE_DEFAULT_BUFFER_LINES
#else
#define DISPLAY_SERVICE_DEFAULT_BUFFER_LINES 40
#endif
#define DISPLAY_SERVICE_INTERNAL_DRAW_BUF_MAX_TOTAL_BYTES (64U * 1024U)
#define DISPLAY_SERVICE_INTERNAL_DMA_HEADROOM_BYTES (64U * 1024U)
#define DISPLAY_SERVICE_DRAW_BUF_ALIGN_BYTES 128U
#define DISPLAY_SERVICE_DRAW_BUF_LARGEST_MARGIN_BYTES 4096U
#define DISPLAY_SERVICE_DEFAULT_TICK_MS 5
#define DISPLAY_SERVICE_DEFAULT_TASK_PERIOD_MS 10
#define DISPLAY_SERVICE_TASK_STACK 8192
#define DISPLAY_SERVICE_TASK_PRIO 5
#define DISPLAY_SERVICE_MAX_SESSIONS 6
#define DISPLAY_SERVICE_MAX_CLIENTS 4
#define DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS 4
#define DISPLAY_SERVICE_SCENE_OWNER_NAME_LEN DISPLAY_SERVICE_OWNER_NAME_LEN
#define DISPLAY_SERVICE_TOUCH_OBSERVER_INDEX_MASK 0xffu
#define DISPLAY_SERVICE_TOUCH_OBSERVER_GENERATION_MASK 0x00ffffffu
#define DISPLAY_SERVICE_EXIT_GESTURE_EDGE_HEIGHT_PCT 3
#define DISPLAY_SERVICE_EXIT_GESTURE_MIN_DY_PCT 30
#define DISPLAY_SERVICE_EXIT_GESTURE_MAX_DX_PCT 15
#define DISPLAY_SERVICE_RAW_STAGING_BYTES (32 * 1024)
#define DISPLAY_SERVICE_RAW_STAGING_MIN_BYTES (4 * 1024)

#if CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN > 1 || CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN > 1
_Static_assert(CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN >= 1 &&
               (CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN & (CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN - 1)) == 0,
               "DISPLAY_SERVICE_AREA_ROUND_X_ALIGN must be a power of two");
_Static_assert(CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN >= 1 &&
               (CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN & (CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN - 1)) == 0,
               "DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN must be a power of two");
#define DISPLAY_SERVICE_AREA_ROUND_X_MASK (CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN - 1)
#define DISPLAY_SERVICE_AREA_ROUND_Y_MASK (CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN - 1)

static void display_service_round_flush_area(lv_area_t *area, void *user_data)
{
    (void)user_data;
    /* LVGL uses inclusive ends. Expand before rendering so the DMA data matches
     * the controller's aligned address window, including the bottom row of each strip. */
    area->x1 &= ~DISPLAY_SERVICE_AREA_ROUND_X_MASK;
    area->x2 |= DISPLAY_SERVICE_AREA_ROUND_X_MASK;
    area->y1 &= ~DISPLAY_SERVICE_AREA_ROUND_Y_MASK;
    area->y2 |= DISPLAY_SERVICE_AREA_ROUND_Y_MASK;
}
#endif

#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_YIELD
/* Yield between LVGL flush checks when the display object resides in PSRAM
 * to avoid busy-polling the shared cache against the SPI completion ISR. */
static void display_service_wait_for_flush(lv_display_t *display)
{
    while (display->flushing) {
        vTaskDelay(1);
    }
}
#endif

typedef void (*display_service_scene_cleanup_cb_t)(void *owner_ctx, void *user_ctx);

typedef enum {
    DISPLAY_SERVICE_SCENE_FLAG_RESTORE_DEFAULT_ON_RELEASE = 1 << 0,
} display_service_scene_flags_t;

typedef struct {
    const char *owner_name;
    void *owner_ctx;
    uint32_t flags;
} display_service_scene_config_t;

typedef struct {
    void *owner_ctx;
    char owner_name[DISPLAY_SERVICE_OWNER_NAME_LEN];
} display_service_client_t;

typedef struct {
    const char *owner_name;
    void *owner_ctx;
    display_service_config_t display_config;
} display_service_client_config_t;

typedef struct {
    display_service_touch_observer_cb_t cb;
    void *user_ctx;
    uint32_t generation;
    bool active;
} display_service_touch_observer_t;

struct display_service_session_t {
    bool active;
    uint32_t generation;
    display_service_mode_t mode;
    uint32_t flags;
    display_service_session_cleanup_cb_t cleanup_cb;
    display_service_session_exit_request_cb_t exit_request_cb;
    void *cleanup_user_ctx;
    char owner_name[DISPLAY_SERVICE_OWNER_NAME_LEN];
    bool exit_gesture_tracking;
    bool exit_gesture_cancelled;
    bool exit_gesture_captured;
    bool exit_request_sent;
    int32_t exit_gesture_start_x;
    int32_t exit_gesture_start_y;
};

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_touch_handle_t touch;
    display_service_info_t info;
    bool raw_rgb565_swap;
    uint8_t *raw_staging;
    size_t raw_staging_bytes;
#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
    bool flush_signal_enabled;
#endif
#if DISPLAY_SERVICE_RAW_TE_ENABLED
    display_service_raw_te_t raw_te; /* Owned by display_service; started/stopped per RAW session under dummy_mutex. */
#endif
    lv_display_t *display;
    lv_indev_t *touch_indev;
    lv_obj_t *idle_screen; // Initial blank screen, owned by the LVGL display.
    lv_obj_t *default_screen;
    lv_obj_t *dummy_input_blocker;
    SemaphoreHandle_t dummy_mutex;
    const char *dummy_owner;
    display_service_touch_snapshot_t touch_snapshot;
    display_service_touch_observer_t touch_observers[DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS];
    display_service_state_observer_cb_t state_observer_cb;
    void *state_observer_user_ctx;
    display_service_client_t clients[DISPLAY_SERVICE_MAX_CLIENTS];
    struct display_service_session_t sessions[DISPLAY_SERVICE_MAX_SESSIONS];
    uint32_t touch_observer_generation;
    uint32_t session_generation;
    size_t client_count;
    void *scene_owner;
    char scene_owner_name[DISPLAY_SERVICE_SCENE_OWNER_NAME_LEN];
    uint32_t scene_flags;
    bool started;
    bool adapter_initialized;
    bool adapter_started;
    bool dummy_draw_enabled;
} display_service_state_t;

EXT_RAM_BSS_ATTR static display_service_state_t s_display;

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT || CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
static bool display_service_uses_panel_io(display_service_panel_interface_t iface)
{
    return iface == DISPLAY_SERVICE_PANEL_INTERFACE_SPI ||
           iface == DISPLAY_SERVICE_PANEL_INTERFACE_I80 ||
           iface == DISPLAY_SERVICE_PANEL_INTERFACE_PARLIO;
}

static bool display_service_uses_lvgl_te_sync(const dev_display_lcd_config_t *lcd_cfg)
{
#if defined(CONFIG_DISPLAY_SERVICE_LVGL_TE_SYNC) && CONFIG_DISPLAY_SERVICE_LVGL_TE_SYNC && \
    defined(CONFIG_DISPLAY_SERVICE_TE_GPIO) && CONFIG_DISPLAY_SERVICE_TE_GPIO >= 0 && \
    defined(CONFIG_SPIRAM) && defined(CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT)
    return lcd_cfg != NULL && lcd_cfg->sub_type != NULL &&
           strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_SPI) == 0;
#else
    (void)lcd_cfg;
    return false;
#endif
}
#endif

#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
#define DISPLAY_SERVICE_FLUSH_WAIT_TIMEOUT_MS 2000

/* Keep ISR-accessed state in internal DRAM because s_display lives in PSRAM. */
typedef struct {
    lv_display_t *display;
    SemaphoreHandle_t flush_done;
    StaticSemaphore_t flush_done_buf;
} display_service_flush_isr_t;

static DRAM_ATTR display_service_flush_isr_t s_flush_isr;

static bool display_service_supports_flush_signal(const dev_display_lcd_config_t *lcd_cfg)
{
    // ASYNC_FULL TE sync owns panel_io completion and drives its own worker semaphore.
    return s_display.io != NULL &&
           display_service_uses_panel_io(s_display.info.panel_interface) &&
           !display_service_uses_lvgl_te_sync(lcd_cfg);
}

static bool IRAM_ATTR display_service_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    (void)io;
    (void)event;
    display_service_flush_isr_t *isr = ctx;
    // Forward every completion, including RAW blits. The adapter alone marks
    // LVGL's buffer ready, before we wake a task waiting to reuse it.
    bool yield = esp_lv_adapter_display_notify_color_trans_done_from_isr(isr->display);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(isr->flush_done, &woken);
    return yield || woken == pdTRUE;
}

static void display_service_wait_for_flush(lv_display_t *display)
{
    // An earlier DMA may have finished during drawing, leaving a token.
    // Recheck the flag after every wake; bound the wait to avoid deadlocking LVGL.
    while (display->flushing) {
        if (xSemaphoreTake(s_flush_isr.flush_done, pdMS_TO_TICKS(DISPLAY_SERVICE_FLUSH_WAIT_TIMEOUT_MS)) != pdTRUE) {
            ESP_LOGE(TAG, "flush wait timed out after %d ms; releasing display buffer",
                     DISPLAY_SERVICE_FLUSH_WAIT_TIMEOUT_MS);
            lv_display_flush_ready(display);
            break;
        }
    }
}

static esp_err_t display_service_enable_flush_signal(void)
{
    const esp_lcd_panel_io_callbacks_t callbacks = {
        .on_color_trans_done = display_service_color_done,
    };
    s_flush_isr.display = s_display.display;
    s_flush_isr.flush_done = xSemaphoreCreateBinaryStatic(&s_flush_isr.flush_done_buf);
    ESP_RETURN_ON_FALSE(s_flush_isr.flush_done, ESP_ERR_NO_MEM, TAG, "create flush semaphore failed");
    esp_err_t err = esp_lcd_panel_io_register_event_callbacks(s_display.io, &callbacks, &s_flush_isr);
    if (err != ESP_OK) {
        vSemaphoreDelete(s_flush_isr.flush_done);
        s_flush_isr.flush_done = NULL;
        s_flush_isr.display = NULL;
        return err;
    }
    s_display.flush_signal_enabled = true;
    lv_display_set_flush_wait_cb(s_display.display, display_service_wait_for_flush);
    return ESP_OK;
}

static void display_service_disable_flush_signal(bool raw_locked)
{
    if (!s_display.flush_signal_enabled) {
        return;
    }
    // Quiesce both producers and drain queued IO transactions before detaching the ISR.
    if (s_display.adapter_started) {
        esp_err_t err = esp_lv_adapter_pause(-1);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pause display failed during flush detach: %s", esp_err_to_name(err));
        }
    }
    bool detached = true;
    if (s_display.io) {
        esp_err_t err = esp_lcd_panel_io_tx_param(s_display.io, -1, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "drain panel IO failed: %s", esp_err_to_name(err));
        }
        const esp_lcd_panel_io_callbacks_t callbacks = {0};
        err = esp_lcd_panel_io_register_event_callbacks(s_display.io, &callbacks, NULL);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "detach panel callback failed: %s", esp_err_to_name(err));
            detached = false;
        }
    }
    if (!raw_locked || !detached) {
        ESP_LOGE(TAG, "keeping flush completion semaphore alive (raw_locked=%d detached=%d)", raw_locked, detached);
        s_display.flush_signal_enabled = false;
        return;
    }
    if (s_flush_isr.flush_done) {
        vSemaphoreDelete(s_flush_isr.flush_done);
        s_flush_isr.flush_done = NULL;
    }
    s_flush_isr.display = NULL;
    s_display.flush_signal_enabled = false;
}
#endif

static esp_err_t display_service_scene_acquire_ex(const display_service_scene_config_t *config);
static esp_err_t display_service_scene_load_screen(void *owner_ctx, lv_obj_t *screen);
static esp_err_t display_service_scene_load_screen_locked(void *owner_ctx, lv_obj_t *screen);
static esp_err_t display_service_scene_release(void *owner_ctx);
static esp_err_t display_service_scene_release_with_cleanup(void *owner_ctx,
                                                            display_service_scene_cleanup_cb_t cleanup_cb,
                                                            void *cleanup_user_ctx);
static esp_err_t display_service_enter_dummy_draw(const char *owner);
static esp_err_t display_service_exit_dummy_draw(const char *owner);
static esp_err_t display_service_dummy_draw_blit(const char *owner, const display_service_raw_blit_t *blit);
static bool display_service_dummy_owner_matches(const char *owner);
static bool display_service_session_valid_unlocked(display_service_session_handle_t session);

static int32_t display_service_abs_i32(int32_t value)
{
    return value < 0 ? -value : value;
}

static int32_t display_service_pct_ceil(int32_t value, int32_t pct)
{
    return (value * pct + 99) / 100;
}

static struct display_service_session_t *display_service_active_exclusive_session(void)
{
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_SESSIONS; i++) {
        struct display_service_session_t *session = &s_display.sessions[i];

        if (!session->active) {
            continue;
        }
        if (session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL && s_display.scene_owner == session) {
            return session;
        }
        if (session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW && s_display.dummy_draw_enabled &&
                display_service_dummy_owner_matches(session->owner_name)) {
            return session;
        }
    }
    return NULL;
}

static bool display_service_process_exit_gesture(struct display_service_session_t *session,
                                                 const display_service_touch_snapshot_t *snapshot,
                                                 int32_t display_width,
                                                 int32_t display_height)
{
    if (!display_service_session_valid_unlocked(session) || snapshot == NULL || display_width <= 0 || display_height <= 0) {
        return false;
    }

    int32_t edge_height = display_service_pct_ceil(display_height, DISPLAY_SERVICE_EXIT_GESTURE_EDGE_HEIGHT_PCT);
    int32_t min_dy = display_service_pct_ceil(display_height, DISPLAY_SERVICE_EXIT_GESTURE_MIN_DY_PCT);
    int32_t max_dx = display_service_pct_ceil(display_width, DISPLAY_SERVICE_EXIT_GESTURE_MAX_DX_PCT);
    bool pressed = snapshot->count > 0;
    int32_t x = pressed ? snapshot->points[0].x : 0;
    int32_t y = pressed ? snapshot->points[0].y : 0;
    if (pressed && !session->exit_gesture_tracking) {
        session->exit_gesture_tracking = true;
        session->exit_gesture_cancelled = false;
        session->exit_gesture_captured = false;
        session->exit_request_sent = false;
        session->exit_gesture_start_x = x;
        session->exit_gesture_start_y = y;
    }
    if (pressed && session->exit_gesture_tracking &&
            display_service_abs_i32(x - session->exit_gesture_start_x) > max_dx) {
        session->exit_gesture_cancelled = true;
    }
    if (pressed && session->exit_gesture_tracking &&
            !session->exit_gesture_cancelled &&
            session->exit_gesture_start_y >= display_height - edge_height &&
            session->exit_gesture_start_y - y >= min_dy) {
        session->exit_gesture_captured = true;
    }

    const bool captured = session->exit_gesture_captured;
    if (captured && !session->exit_request_sent && session->exit_request_cb != NULL) {
        session->exit_request_sent = true;
        ESP_LOGI(TAG, "display shell exit gesture: owner=%s", session->owner_name);
        session->exit_request_cb(session, session->cleanup_user_ctx);
    }
    if (!pressed) {
        session->exit_gesture_tracking = false;
        session->exit_gesture_cancelled = false;
        session->exit_gesture_captured = false;
    }
    return captured;
}

static bool display_service_dummy_owner_matches(const char *owner)
{
    return owner != NULL && s_display.dummy_owner != NULL &&
           strcmp(s_display.dummy_owner, owner) == 0;
}

static esp_err_t display_service_dummy_lock(void)
{
    ESP_RETURN_ON_FALSE(s_display.dummy_mutex != NULL, ESP_ERR_INVALID_STATE,
                        TAG, "dummy draw mutex missing");
    ESP_RETURN_ON_FALSE(xSemaphoreTake(s_display.dummy_mutex, pdMS_TO_TICKS(1000)) == pdTRUE,
                        ESP_ERR_TIMEOUT, TAG, "dummy draw mutex timeout");
    return ESP_OK;
}

static void display_service_dummy_unlock(void)
{
    if (s_display.dummy_mutex != NULL) {
        xSemaphoreGive(s_display.dummy_mutex);
    }
}

static void display_service_clear_scene_locked(void)
{
    s_display.scene_owner = NULL;
    s_display.scene_owner_name[0] = '\0';
    s_display.scene_flags = 0;
}

static bool display_service_session_slot_contains(const struct display_service_session_t *session)
{
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_SESSIONS; i++) {
        if (session == &s_display.sessions[i]) {
            return true;
        }
    }
    return false;
}

static bool display_service_session_valid_unlocked(display_service_session_handle_t session)
{
    return session != NULL && display_service_session_slot_contains(session) && session->active;
}

static struct display_service_session_t *display_service_alloc_session_slot(void)
{
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_SESSIONS; i++) {
        if (!s_display.sessions[i].active) {
            return &s_display.sessions[i];
        }
    }
    return NULL;
}

static uint32_t display_service_session_flags_to_scene_flags(uint32_t flags)
{
    uint32_t scene_flags = 0;

    if (flags & DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE) {
        scene_flags |= DISPLAY_SERVICE_SCENE_FLAG_RESTORE_DEFAULT_ON_RELEASE;
    }
    return scene_flags;
}

static void display_service_session_scene_cleanup_bridge(void *owner_ctx, void *user_ctx)
{
    display_service_session_handle_t session = (display_service_session_handle_t)owner_ctx;
    (void)user_ctx;

    if (display_service_session_valid_unlocked(session) && session->cleanup_cb != NULL) {
        session->cleanup_cb(session, session->cleanup_user_ctx);
    }
}

static bool display_service_should_auto_stop_locked(void)
{
    return s_display.started &&
           s_display.client_count == 0 &&
           s_display.scene_owner == NULL &&
           !s_display.dummy_draw_enabled;
}

static int display_service_find_client_locked(void *owner_ctx)
{
    for (size_t i = 0; i < s_display.client_count; i++) {
        if (s_display.clients[i].owner_ctx == owner_ctx) {
            return (int)i;
        }
    }
    return -1;
}

static esp_err_t display_service_add_client_locked(const display_service_client_config_t *config)
{
    int index = display_service_find_client_locked(config->owner_ctx);

    if (index >= 0) {
        strlcpy(s_display.clients[index].owner_name, config->owner_name, sizeof(s_display.clients[index].owner_name));
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(s_display.client_count < DISPLAY_SERVICE_MAX_CLIENTS,
                        ESP_ERR_NO_MEM, TAG, "display client slots exhausted");
    s_display.clients[s_display.client_count].owner_ctx = config->owner_ctx;
    strlcpy(s_display.clients[s_display.client_count].owner_name, config->owner_name,
            sizeof(s_display.clients[s_display.client_count].owner_name));
    s_display.client_count++;
    return ESP_OK;
}

static bool display_service_remove_client_locked(void *owner_ctx)
{
    int index = display_service_find_client_locked(owner_ctx);

    if (index < 0) {
        return false;
    }
    size_t pos = (size_t)index;
    if (pos + 1 < s_display.client_count) {
        memmove(&s_display.clients[pos],
                &s_display.clients[pos + 1],
                (s_display.client_count - pos - 1) * sizeof(s_display.clients[0]));
    }
    s_display.client_count--;
    memset(&s_display.clients[s_display.client_count], 0, sizeof(s_display.clients[0]));
    return true;
}

static display_service_touch_observer_handle_t display_service_make_touch_observer_handle(size_t index, uint32_t generation)
{
    return (display_service_touch_observer_handle_t)((generation << 8) | (uint32_t)(index + 1));
}

static uint32_t display_service_next_touch_observer_generation(void)
{
    s_display.touch_observer_generation = (s_display.touch_observer_generation + 1) & DISPLAY_SERVICE_TOUCH_OBSERVER_GENERATION_MASK;
    if (s_display.touch_observer_generation == 0) {
        s_display.touch_observer_generation = 1;
    }
    return s_display.touch_observer_generation;
}

static void display_service_notify_touch_observers(const display_service_touch_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS; i++) {
        if (s_display.touch_observers[i].active && s_display.touch_observers[i].cb != NULL) {
            s_display.touch_observers[i].cb(snapshot, s_display.touch_observers[i].user_ctx);
        }
    }
}

static void display_service_notify_state_observer(display_service_state_event_t event)
{
    display_service_state_observer_cb_t cb = NULL;
    void *user_ctx = NULL;

    if (display_service_lock() == ESP_OK) {
        cb = s_display.state_observer_cb;
        user_ctx = s_display.state_observer_user_ctx;
        display_service_unlock();
    }

    if (cb != NULL) {
        cb(event, user_ctx);
    }
}

static esp_err_t display_service_create_dummy_input_blocker_locked(void)
{
    if (s_display.dummy_input_blocker != NULL) {
        lv_obj_move_foreground(s_display.dummy_input_blocker);
        return ESP_OK;
    }
    s_display.dummy_input_blocker = lv_obj_create(lv_layer_top());
    ESP_RETURN_ON_FALSE(s_display.dummy_input_blocker != NULL, ESP_ERR_NO_MEM,
                        TAG, "create dummy input blocker failed");
    lv_obj_remove_style_all(s_display.dummy_input_blocker);
    lv_obj_set_size(s_display.dummy_input_blocker, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_display.dummy_input_blocker, 0, 0);
    lv_obj_set_style_bg_opa(s_display.dummy_input_blocker, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_display.dummy_input_blocker, LV_OBJ_FLAG_SCROLLABLE);
    /* Keep dummy draw touches from reaching the underlying LVGL UI. */
    lv_obj_add_flag(s_display.dummy_input_blocker, LV_OBJ_FLAG_CLICKABLE);
    return ESP_OK;
}

static void display_service_delete_dummy_input_blocker_locked(void)
{
    if (s_display.dummy_input_blocker != NULL) {
        lv_obj_delete(s_display.dummy_input_blocker);
        s_display.dummy_input_blocker = NULL;
    }
}

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT || \
    CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT || \
    CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_3WIRE_SPI_SUPPORT
static esp_lv_adapter_rotation_t display_service_get_rotation(const dev_display_lcd_config_t *lcd_cfg)
{
    if (lcd_cfg->swap_xy) {
        return lcd_cfg->mirror_x ? ESP_LV_ADAPTER_ROTATE_90 : ESP_LV_ADAPTER_ROTATE_270;
    }
    return (lcd_cfg->mirror_x || lcd_cfg->mirror_y) ?
           ESP_LV_ADAPTER_ROTATE_180 : ESP_LV_ADAPTER_ROTATE_0;
}

static esp_lv_adapter_tear_avoid_mode_t display_service_get_tear_mode(uint8_t num_fbs)
{
    if (num_fbs >= 3) {
        return ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL;
    }
    if (num_fbs == 2) {
        return ESP_LV_ADAPTER_TEAR_AVOID_MODE_DOUBLE_PARTIAL;
    }
    return ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE;
}
#endif

static lv_display_t *display_service_register_adapter_display(const dev_display_lcd_config_t *lcd_cfg,
                                                              const dev_display_lcd_handles_t *lcd_handles,
                                                              uint32_t buffer_lines)
{
    esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    esp_lv_adapter_display_config_t disp_cfg;

    if (!lcd_cfg || !lcd_handles || !lcd_handles->panel_handle) {
        return NULL;
    }
    if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_DSI) == 0) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT
        rotation = display_service_get_rotation(lcd_cfg);
        disp_cfg = ESP_LV_ADAPTER_DISPLAY_MIPI_DEFAULT_CONFIG(lcd_handles->panel_handle,
                                                              lcd_handles->io_handle,
                                                              lcd_cfg->lcd_width,
                                                              lcd_cfg->lcd_height,
                                                              rotation);
        disp_cfg.tear_avoid_mode = display_service_get_tear_mode(lcd_cfg->sub_cfg.dsi.dpi_config.num_fbs);
#else
        return NULL;
#endif
    } else if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB) == 0 ||
               strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI) == 0) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT || CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_3WIRE_SPI_SUPPORT
        rotation = display_service_get_rotation(lcd_cfg);
        disp_cfg = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(lcd_handles->panel_handle,
                                                             lcd_handles->io_handle,
                                                             lcd_cfg->lcd_width,
                                                             lcd_cfg->lcd_height,
                                                             rotation);
        if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI) == 0) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_3WIRE_SPI_SUPPORT
            disp_cfg.tear_avoid_mode =
                display_service_get_tear_mode(lcd_cfg->sub_cfg.rgb_3wire_spi.rgb_panel_config.num_fbs);
#endif
        } else {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT
            disp_cfg.tear_avoid_mode = display_service_get_tear_mode(lcd_cfg->sub_cfg.rgb.panel_config.num_fbs);
#endif
        }
#else
        return NULL;
#endif
    } else if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_SPI) == 0 ||
               strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_I80) == 0 ||
               strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_PARLIO) == 0) {
#if defined(CONFIG_DISPLAY_SERVICE_LVGL_TE_SYNC) && CONFIG_DISPLAY_SERVICE_LVGL_TE_SYNC && defined(CONFIG_DISPLAY_SERVICE_TE_GPIO) && CONFIG_DISPLAY_SERVICE_TE_GPIO >= 0 && defined(CONFIG_SPIRAM) && defined(CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT)
#ifndef ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_TE_HIGH_PERFORMANCE_CONFIG
#error "CONFIG_DISPLAY_SERVICE_LVGL_TE_SYNC requires esp_lvgl_adapter >= 0.8.0~1"
#endif
        if (display_service_uses_lvgl_te_sync(lcd_cfg)) {
            uint8_t data_lines = lcd_cfg->sub_cfg.spi.io_spi_config.flags.octal_mode ? 8 :
                                 (lcd_cfg->sub_cfg.spi.io_spi_config.flags.quad_mode ? 4 : 1);
            uint8_t bpp = lcd_cfg->bits_per_pixel ? (uint8_t)lcd_cfg->bits_per_pixel : 16;
            disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_TE_HIGH_PERFORMANCE_CONFIG(
                           lcd_handles->panel_handle,
                           lcd_handles->io_handle,
                           lcd_cfg->lcd_width,
                           lcd_cfg->lcd_height,
                           rotation,
                           CONFIG_DISPLAY_SERVICE_TE_GPIO,
                           (uint32_t)lcd_cfg->sub_cfg.spi.io_spi_config.pclk_hz,
                           data_lines,
                           bpp);
            disp_cfg.te_sync.bounce_buffer_enabled = true;
            disp_cfg.te_sync.bounce_buffer_rows = CONFIG_DISPLAY_SERVICE_LVGL_TE_BOUNCE_ROWS;
        } else
#endif
#ifdef CONFIG_SPIRAM
        {
            disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_DEFAULT_CONFIG(lcd_handles->panel_handle,
                                                                            lcd_handles->io_handle,
                                                                            lcd_cfg->lcd_width,
                                                                            lcd_cfg->lcd_height,
                                                                            rotation);
        }
#else
        {
            disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITHOUT_PSRAM_DEFAULT_CONFIG(lcd_handles->panel_handle,
                                                                               lcd_handles->io_handle,
                                                                               lcd_cfg->lcd_width,
                                                                               lcd_cfg->lcd_height,
                                                                               rotation);
        }
#endif
    } else {
        ESP_LOGE(TAG, "unsupported LCD sub_type: %s", lcd_cfg->sub_type ? lcd_cfg->sub_type : "(null)");
        return NULL;
    }
    if ((disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE ||
            disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_DOUBLE_PARTIAL ||
            disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL) &&
            buffer_lines > 0 && buffer_lines <= lcd_cfg->lcd_height) {
        disp_cfg.profile.buffer_height = (uint16_t)buffer_lines;
    }
    bool switched_to_internal = false;
#ifdef CONFIG_SPIRAM
    if (disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE &&
            disp_cfg.profile.interface == ESP_LV_ADAPTER_PANEL_IF_OTHER &&
            disp_cfg.profile.use_psram &&
            disp_cfg.profile.require_double_buffer) {
        size_t bytes_per_px = lcd_cfg->bits_per_pixel > 0 ? (size_t)((lcd_cfg->bits_per_pixel + 7U) / 8U) : 2U;
        uint64_t raw_bytes_u64 = (uint64_t)lcd_cfg->lcd_width * disp_cfg.profile.buffer_height * bytes_per_px;
        if (raw_bytes_u64 <= DISPLAY_SERVICE_INTERNAL_DRAW_BUF_MAX_TOTAL_BYTES) {
            size_t raw_bytes = (size_t)raw_bytes_u64;
            size_t aligned_buf_bytes = (raw_bytes + DISPLAY_SERVICE_DRAW_BUF_ALIGN_BYTES - 1U) &
                                       ~(DISPLAY_SERVICE_DRAW_BUF_ALIGN_BYTES - 1U);
            size_t total_bytes = aligned_buf_bytes * 2U;
            size_t free_dma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            size_t largest_dma = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            /* Keep SPI partial draw buffers in internal DMA RAM when headroom permits to avoid PSRAM bounce copies and cache contention. */
            if (total_bytes <= DISPLAY_SERVICE_INTERNAL_DRAW_BUF_MAX_TOTAL_BYTES &&
                    free_dma >= total_bytes + DISPLAY_SERVICE_INTERNAL_DMA_HEADROOM_BYTES &&
                    largest_dma >= total_bytes + DISPLAY_SERVICE_DRAW_BUF_LARGEST_MARGIN_BYTES) {
                disp_cfg.profile.use_psram = false;
                switched_to_internal = true;
            }
        }
    }
#endif
    /* Serial and parallel IO panels keep the default tear mode and never switch framebuffers. */
    bool raw_frames = rotation == ESP_LV_ADAPTER_ROTATE_0 && !s_display.raw_rgb565_swap &&
                      (disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_DOUBLE_PARTIAL ||
                       disp_cfg.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL) &&
                      (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_DSI) == 0 ||
                       strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB) == 0 ||
                       strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI) == 0);
    s_display.info.raw_frame_count = raw_frames ? esp_lv_adapter_get_required_frame_buffer_count(disp_cfg.tear_avoid_mode, rotation) : 0;
    ESP_LOGI(TAG, "register LVGL adapter display: sub_type=%s size=%ux%u rotation=%d tear=%d buf_lines=%u buf_mem=%s",
             lcd_cfg->sub_type, lcd_cfg->lcd_width, lcd_cfg->lcd_height,
             (int)rotation, (int)disp_cfg.tear_avoid_mode,
             (unsigned)disp_cfg.profile.buffer_height,
             disp_cfg.profile.use_psram ? "psram" : "internal");
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    if (!disp && switched_to_internal) {
        ESP_LOGW(TAG, "internal DMA draw buffer allocation failed, falling back to PSRAM");
        disp_cfg.profile.use_psram = true;
        disp = esp_lv_adapter_register_display(&disp_cfg);
    }
    return disp;
}

static bool display_service_publish_touch_snapshot(const esp_lcd_touch_point_data_t *points, uint8_t count)
{
    display_service_touch_snapshot_t snapshot = {
        .count = count < DISPLAY_SERVICE_TOUCH_MAX_POINTS ? count : DISPLAY_SERVICE_TOUCH_MAX_POINTS,
    };

    for (uint8_t i = 0; i < snapshot.count; i++) {
        snapshot.points[i].id = points[i].track_id;
        snapshot.points[i].x = points[i].x;
        snapshot.points[i].y = points[i].y;
    }
    struct display_service_session_t *session = display_service_active_exclusive_session();
    int32_t display_width = s_display.display != NULL ? lv_display_get_horizontal_resolution(s_display.display) : 0;
    int32_t display_height = s_display.display != NULL ? lv_display_get_vertical_resolution(s_display.display) : 0;
    bool captured = display_service_process_exit_gesture(session, &snapshot, display_width, display_height);
    if (captured) {
        snapshot.count = 0;
    }

    s_display.touch_snapshot = snapshot;
    display_service_notify_touch_observers(&s_display.touch_snapshot);
    return captured;
}

static esp_err_t display_service_touch_read_cb(esp_lcd_touch_handle_t tp,
                                               esp_lcd_touch_point_data_t *points,
                                               uint8_t *count,
                                               uint8_t max_count,
                                               void *user_ctx)
{
    /* The adapter invokes this callback from the LVGL task while holding its lock. */
    (void)user_ctx;
    if (tp == NULL || points == NULL || count == NULL || max_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    *count = 0;
    esp_err_t err = esp_lcd_touch_read_data(tp);
    if (err == ESP_OK) {
        err = esp_lcd_touch_get_data(tp, points, count, max_count);
    }
    if (err != ESP_OK || *count > max_count) {
        ESP_LOGW(TAG, "touch sample failed: %s", esp_err_to_name(err != ESP_OK ? err : ESP_ERR_INVALID_SIZE));
        (void)display_service_publish_touch_snapshot(NULL, 0);
        return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
    }

    for (uint8_t i = 0; i < *count; i++) {
        for (uint8_t j = 0; j < i; j++) {
            if (points[i].track_id == points[j].track_id) {
                ESP_LOGW(TAG, "touch sample has duplicate track ID: %u", points[i].track_id);
                *count = 0;
                (void)display_service_publish_touch_snapshot(NULL, 0);
                return ESP_ERR_INVALID_STATE;
            }
        }
    }

    if (display_service_publish_touch_snapshot(points, *count)) {
        *count = 0;
    }
    return ESP_OK;
}

static esp_err_t display_service_load_board_display(dev_display_lcd_config_t **out_lcd_cfg,
                                                    dev_display_lcd_handles_t **out_lcd_handles)
{
#if !CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
    return ESP_ERR_NOT_SUPPORTED;
#else
    void *lcd_handle = NULL;
    void *lcd_config = NULL;

    ESP_RETURN_ON_ERROR(esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, &lcd_handle),
                        TAG, "get display_lcd handle failed");
    ESP_RETURN_ON_ERROR(esp_board_manager_get_device_config(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, &lcd_config),
                        TAG, "get display_lcd config failed");

    dev_display_lcd_handles_t *lcd_handles = (dev_display_lcd_handles_t *)lcd_handle;
    dev_display_lcd_config_t *lcd_cfg = (dev_display_lcd_config_t *)lcd_config;

    ESP_RETURN_ON_FALSE(lcd_handles && lcd_cfg && lcd_handles->panel_handle,
                        ESP_ERR_INVALID_STATE, TAG, "display_lcd handle/config invalid");

    if (out_lcd_cfg) {
        *out_lcd_cfg = lcd_cfg;
    }
    if (out_lcd_handles) {
        *out_lcd_handles = lcd_handles;
    }
    s_display.panel = lcd_handles->panel_handle;
    s_display.io = lcd_handles->io_handle;
    s_display.info.width = lcd_cfg->lcd_width;
    s_display.info.height = lcd_cfg->lcd_height;
    s_display.info.bits_per_pixel = lcd_cfg->bits_per_pixel;
    if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_DSI) == 0) {
        s_display.info.panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_DSI;
    } else if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB) == 0 ||
               strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI) == 0) {
        s_display.info.panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_RGB;
    } else if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_I80) == 0) {
        s_display.info.panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_I80;
    } else if (strcmp(lcd_cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_PARLIO) == 0) {
        s_display.info.panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_PARLIO;
    } else {
        s_display.info.panel_interface = DISPLAY_SERVICE_PANEL_INTERFACE_SPI;
    }
    /* RAW RGB565 pixels are little-endian; serial and parallel panel IO sends the high byte first, as the LVGL flush does. */
    s_display.raw_rgb565_swap = lcd_cfg->bits_per_pixel == 16 &&
                                display_service_uses_panel_io(s_display.info.panel_interface);
    (void)esp_lcd_panel_disp_on_off(s_display.panel, true);
    return ESP_OK;
#endif
}

static void display_service_load_board_touch(void)
{
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
    void *touch_handle = NULL;

    if (esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_LCD_TOUCH, &touch_handle) != ESP_OK) {
        ESP_LOGI(TAG, "touch disabled: handle not found");
        return;
    }
    dev_lcd_touch_handles_t *touch_handles = (dev_lcd_touch_handles_t *)touch_handle;
    if (touch_handles && touch_handles->touch_handle) {
        s_display.touch = touch_handles->touch_handle;
    }
#else
    ESP_LOGI(TAG, "touch disabled: board touch support off");
#endif
}

esp_err_t display_service_start(const display_service_config_t *config)
{
    esp_err_t ret;
    uint32_t buffer_lines = config && config->buffer_lines ?
                            config->buffer_lines : DISPLAY_SERVICE_DEFAULT_BUFFER_LINES;
    uint32_t tick_ms = config && config->tick_ms ?
                       config->tick_ms : DISPLAY_SERVICE_DEFAULT_TICK_MS;
    dev_display_lcd_config_t *lcd_cfg = NULL;
    dev_display_lcd_handles_t *lcd_handles = NULL;

    if (s_display.started) {
        return ESP_OK;
    }

    ESP_GOTO_ON_ERROR(display_service_load_board_display(&lcd_cfg, &lcd_handles), fail, TAG, "load display failed");
#if CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN > 1
    s_display.info.raw_x_alignment = CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN;
#endif
#if CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN > 1
    s_display.info.raw_y_alignment = CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN;
#endif
    display_service_load_board_touch();
    s_display.info.touch_available = s_display.touch != NULL;
    ESP_GOTO_ON_FALSE(buffer_lines > 0 && buffer_lines <= lcd_cfg->lcd_height,
                      ESP_ERR_INVALID_ARG, fail, TAG, "invalid buffer lines");

    if (!s_display.dummy_mutex) {
        s_display.dummy_mutex = xSemaphoreCreateMutex();
        ESP_GOTO_ON_FALSE(s_display.dummy_mutex != NULL, ESP_ERR_NO_MEM,
                          fail, TAG, "create dummy draw mutex failed");
    }

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_priority = DISPLAY_SERVICE_TASK_PRIO;
    adapter_config.task_stack_size = DISPLAY_SERVICE_TASK_STACK;
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1 && !CONFIG_DISPLAY_SERVICE_PIN_TASKS_TO_CPU0
    adapter_config.task_core_id = 1;
#else
    adapter_config.task_core_id = 0;
#endif
    adapter_config.tick_period_ms = tick_ms;
    adapter_config.task_max_delay_ms = config && config->task_period_ms ?
                                       config->task_period_ms : DISPLAY_SERVICE_DEFAULT_TASK_PERIOD_MS;
    ESP_GOTO_ON_ERROR(esp_lv_adapter_init(&adapter_config), fail, TAG, "init LVGL adapter failed");
    s_display.adapter_initialized = true;

#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
    bool use_signal_flush = display_service_supports_flush_signal(lcd_cfg);
    if (use_signal_flush) {
        ESP_GOTO_ON_ERROR(esp_lv_adapter_set_default_display_idf_callback_registration_enabled(false),
                          fail, TAG, "take ownership of panel callbacks failed");
    }
#endif
    s_display.display = display_service_register_adapter_display(lcd_cfg, lcd_handles, buffer_lines);
    ESP_GOTO_ON_FALSE(s_display.display != NULL, ESP_FAIL, fail, TAG, "register LVGL adapter display failed");
#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
    if (use_signal_flush) {
        ESP_GOTO_ON_ERROR(display_service_enable_flush_signal(), fail, TAG, "register flush signal failed");
    }
#elif CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_YIELD
    lv_display_set_flush_wait_cb(s_display.display, display_service_wait_for_flush);
#endif
#if CONFIG_DISPLAY_SERVICE_AREA_ROUND_X_ALIGN > 1 || CONFIG_DISPLAY_SERVICE_AREA_ROUND_Y_ALIGN > 1
    ESP_GOTO_ON_ERROR(esp_lv_adapter_set_area_rounder_cb(s_display.display, display_service_round_flush_area, NULL),
                      fail, TAG, "register flush area rounder failed");
#endif
    s_display.idle_screen = lv_display_get_screen_active(s_display.display);

    if (s_display.touch) {
        esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(s_display.display, s_display.touch);
#if CONFIG_ESP_LCD_TOUCH_MAX_POINTS > 1
        touch_config.multi_touch.mode = ESP_LV_ADAPTER_TOUCH_MODE_MULTI_CONTROL;
        touch_config.multi_touch.pointers = CONFIG_ESP_LCD_TOUCH_MAX_POINTS;
#endif
        touch_config.callbacks.custom_touch_read = display_service_touch_read_cb;
        s_display.touch_indev = esp_lv_adapter_register_touch(&touch_config);
        ESP_GOTO_ON_FALSE(s_display.touch_indev != NULL, ESP_FAIL, fail, TAG, "register touch input failed");
    }

#if DISPLAY_SERVICE_RAW_TE_ENABLED
    ESP_GOTO_ON_ERROR(display_service_raw_te_create(CONFIG_DISPLAY_SERVICE_TE_GPIO, s_display.info.height,
                                                    &s_display.raw_te),
                      fail, TAG, "init RAW TE sync failed");
#endif

    ESP_GOTO_ON_ERROR(esp_lv_adapter_start(), fail, TAG, "start LVGL adapter failed");
    s_display.adapter_started = true;
    s_display.started = true;

    ESP_LOGI(TAG, "started display service: %ux%u raw_rgb565_swap=%d", lcd_cfg->lcd_width, lcd_cfg->lcd_height, (int)s_display.raw_rgb565_swap);
    return ESP_OK;

fail:
    display_service_stop();
    return ret;
}

void display_service_stop(void)
{
    /* RAW transfers run without the LVGL lock; wait for one in flight before tearing the display down. */
    bool raw_locked = s_display.dummy_mutex != NULL && display_service_dummy_lock() == ESP_OK;
    if (s_display.dummy_mutex && !raw_locked) {
        ESP_LOGW(TAG, "timed out waiting for RAW draw mutex during stop");
    }
#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
    display_service_disable_flush_signal(raw_locked);
#endif
    if (s_display.adapter_initialized && display_service_lock() == ESP_OK) {
        s_display.started = false;
        display_service_delete_dummy_input_blocker_locked();
        display_service_clear_scene_locked();
        memset(s_display.clients, 0, sizeof(s_display.clients));
        memset(s_display.sessions, 0, sizeof(s_display.sessions));
        s_display.client_count = 0;
        display_service_unlock();
    }
    if (s_display.touch_indev) {
        esp_err_t err = esp_lv_adapter_unregister_touch(s_display.touch_indev);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "unregister touch input failed: %s", esp_err_to_name(err));
        }
        s_display.touch_indev = NULL;
    }
    if (s_display.dummy_draw_enabled && s_display.display) {
        (void)esp_lv_adapter_set_dummy_draw(s_display.display, false);
    }
#if DISPLAY_SERVICE_RAW_TE_ENABLED
    display_service_raw_te_delete(s_display.raw_te);
    s_display.raw_te = NULL;
#endif
    if (s_display.display) {
        esp_lv_adapter_unregister_display(s_display.display);
        s_display.display = NULL;
    }
    if (s_display.adapter_initialized) {
        (void)esp_lv_adapter_deinit();
#if CONFIG_DISPLAY_SERVICE_FLUSH_WAIT_SIGNAL
        (void)esp_lv_adapter_set_default_display_idf_callback_registration_enabled(true);
#endif
        s_display.adapter_initialized = false;
        s_display.adapter_started = false;
    }
    heap_caps_free(s_display.raw_staging);
    s_display.raw_staging = NULL;
    s_display.raw_staging_bytes = 0;
    s_display.raw_rgb565_swap = false;
    if (raw_locked) {
        display_service_dummy_unlock();
    }
    if (s_display.dummy_mutex) {
        vSemaphoreDelete(s_display.dummy_mutex);
        s_display.dummy_mutex = NULL;
    }
    s_display.panel = NULL;
    s_display.io = NULL;
    s_display.touch = NULL;
    memset(&s_display.info, 0, sizeof(s_display.info));
    memset(&s_display.touch_snapshot, 0, sizeof(s_display.touch_snapshot));
    s_display.dummy_owner = NULL;
    memset(s_display.touch_observers, 0, sizeof(s_display.touch_observers));
    s_display.state_observer_cb = NULL;
    s_display.state_observer_user_ctx = NULL;
    memset(s_display.clients, 0, sizeof(s_display.clients));
    memset(s_display.sessions, 0, sizeof(s_display.sessions));
    s_display.client_count = 0;
    s_display.idle_screen = NULL;
    s_display.default_screen = NULL;
    s_display.scene_owner_name[0] = '\0';
    s_display.scene_flags = 0;
    s_display.dummy_draw_enabled = false;
}

bool display_service_is_started(void)
{
    return s_display.started;
}

esp_err_t display_service_open(const display_service_session_config_t *config,
                               display_service_session_handle_t *ret_session)
{
    esp_err_t err;
    struct display_service_session_t *session = NULL;

    ESP_RETURN_ON_FALSE(config != NULL && ret_session != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "session config/output missing");
    ESP_RETURN_ON_FALSE(config->owner_name != NULL && config->owner_name[0] != '\0',
                        ESP_ERR_INVALID_ARG, TAG, "session owner name missing");
    ESP_RETURN_ON_FALSE(config->mode == DISPLAY_SERVICE_MODE_SHARED_LVGL ||
                        config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL ||
                        config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
                        ESP_ERR_INVALID_ARG, TAG, "invalid session mode");
    *ret_session = NULL;

    err = display_service_start(&config->display_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open session display start failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    session = display_service_alloc_session_slot();
    if (session == NULL) {
        display_service_unlock();
        ESP_LOGE(TAG, "display session slots exhausted");
        return ESP_ERR_NO_MEM;
    }
    memset(session, 0, sizeof(*session));
    session->active = true;
    session->generation = ++s_display.session_generation;
    session->mode = config->mode;
    session->flags = config->flags;
    session->cleanup_cb = config->cleanup_cb;
    session->exit_request_cb = config->exit_request_cb;
    session->cleanup_user_ctx = config->user_ctx;
    strlcpy(session->owner_name, config->owner_name, sizeof(session->owner_name));
    err = display_service_add_client_locked(&(display_service_client_config_t) {
        .owner_name = session->owner_name,
        .owner_ctx = session,
        .display_config = config->display_config,
    });
    display_service_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open session add client failed: %s", esp_err_to_name(err));
        session->active = false;
        return err;
    }

    if (config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL) {
        err = display_service_scene_acquire_ex(&(display_service_scene_config_t) {
            .owner_name = session->owner_name,
            .owner_ctx = session,
            .flags = display_service_session_flags_to_scene_flags(config->flags),
        });
    } else if (config->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        err = display_service_enter_dummy_draw(session->owner_name);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open session exclusive enter failed: %s", esp_err_to_name(err));
        if (display_service_lock() == ESP_OK) {
            (void)display_service_remove_client_locked(session);
            display_service_unlock();
        }
        session->active = false;
        return err;
    }

    *ret_session = session;
    ESP_LOGI(TAG, "display session opened: owner=%s mode=%d", session->owner_name, (int)session->mode);
    return ESP_OK;
}

esp_err_t display_service_close(display_service_session_handle_t session)
{
    esp_err_t err = ESP_OK;
    display_service_mode_t mode;
    display_service_session_cleanup_cb_t cleanup_cb;
    void *cleanup_user_ctx;
    char owner_name[DISPLAY_SERVICE_OWNER_NAME_LEN];
    bool should_stop = false;

    ESP_RETURN_ON_FALSE(display_service_session_valid_unlocked(session),
                        ESP_ERR_INVALID_ARG, TAG, "invalid display session");
    mode = session->mode;
    cleanup_cb = session->cleanup_cb;
    cleanup_user_ctx = session->cleanup_user_ctx;
    strlcpy(owner_name, session->owner_name, sizeof(owner_name));

    if (mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW) {
        err = display_service_exit_dummy_draw(owner_name);
    } else if (mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL) {
        err = cleanup_cb != NULL ?
              display_service_scene_release_with_cleanup(session,
                                                         display_service_session_scene_cleanup_bridge,
                                                         NULL) :
              display_service_scene_release(session);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "close session exclusive exit failed: %s", esp_err_to_name(err));
        return err;
    }
    if (mode != DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL && cleanup_cb != NULL) {
        cleanup_cb(session, cleanup_user_ctx);
    }

    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    (void)display_service_remove_client_locked(session);
    memset(session, 0, sizeof(*session));
    should_stop = display_service_should_auto_stop_locked();
    display_service_unlock();
    ESP_LOGI(TAG, "display session closed: owner=%s", owner_name);

    if (should_stop) {
        display_service_stop();
    }
    return ESP_OK;
}

bool display_service_session_is_valid(display_service_session_handle_t session)
{
    return display_service_session_valid_unlocked(session);
}

esp_err_t display_service_session_load_screen_locked(display_service_session_handle_t session, lv_obj_t *screen)
{
    ESP_RETURN_ON_FALSE(display_service_session_valid_unlocked(session),
                        ESP_ERR_INVALID_ARG, TAG, "invalid display session");
    ESP_RETURN_ON_FALSE(session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
                        ESP_ERR_INVALID_STATE, TAG, "session is not exclusive LVGL");
    return display_service_scene_load_screen_locked(session, screen);
}

esp_err_t display_service_session_load_screen(display_service_session_handle_t session, lv_obj_t *screen)
{
    ESP_RETURN_ON_FALSE(display_service_session_valid_unlocked(session),
                        ESP_ERR_INVALID_ARG, TAG, "invalid display session");
    ESP_RETURN_ON_FALSE(session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,
                        ESP_ERR_INVALID_STATE, TAG, "session is not exclusive LVGL");
    return display_service_scene_load_screen(session, screen);
}

lv_display_t *display_service_session_display(display_service_session_handle_t session)
{
    return display_service_session_is_valid(session) ? s_display.display : NULL;
}

esp_err_t display_service_session_get_info(display_service_session_handle_t session, display_service_info_t *info)
{
    ESP_RETURN_ON_FALSE(info != NULL, ESP_ERR_INVALID_ARG, TAG, "display info output missing");
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (display_service_session_valid_unlocked(session)) {
        *info = s_display.info;
        err = ESP_OK;
    }
    display_service_unlock();
    return err;
}

esp_err_t display_service_session_raw_blit(display_service_session_handle_t session,
                                           const display_service_raw_blit_t *blit)
{
    ESP_RETURN_ON_FALSE(display_service_session_valid_unlocked(session),
                        ESP_ERR_INVALID_ARG, TAG, "invalid display session");
    ESP_RETURN_ON_FALSE(blit != NULL, ESP_ERR_INVALID_ARG, TAG, "raw blit config missing");
    ESP_RETURN_ON_FALSE(session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
                        ESP_ERR_INVALID_STATE, TAG, "session is not exclusive raw");
    return display_service_dummy_draw_blit(session->owner_name, blit);
}

/* Takes both RAW locks and checks that the session still owns an active, frame-capable RAW mode. */
static esp_err_t display_service_raw_frame_lock(display_service_session_handle_t session)
{
    ESP_RETURN_ON_FALSE(display_service_session_valid_unlocked(session), ESP_ERR_INVALID_ARG, TAG, "invalid display session");
    ESP_RETURN_ON_FALSE(session->mode == DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW, ESP_ERR_INVALID_STATE, TAG,
                        "session is not exclusive raw");
    ESP_RETURN_ON_ERROR(display_service_dummy_lock(), TAG, "dummy lock failed");
    esp_err_t ret = display_service_lock();
    if (ret != ESP_OK) {
        display_service_dummy_unlock();
        return ret;
    }
    if (!s_display.dummy_draw_enabled || !display_service_dummy_owner_matches(session->owner_name) ||
            s_display.display == NULL) {
        ret = ESP_ERR_INVALID_STATE;
    } else if (s_display.info.raw_frame_count == 0) {
        ret = ESP_ERR_NOT_SUPPORTED;
    }
    if (ret != ESP_OK) {
        display_service_unlock();
        display_service_dummy_unlock();
    }
    return ret;
}

esp_err_t display_service_session_raw_frame_acquire(display_service_session_handle_t session,
                                                    display_service_raw_frame_t *frame)
{
    ESP_RETURN_ON_FALSE(frame != NULL, ESP_ERR_INVALID_ARG, TAG, "frame output missing");
    memset(frame, 0, sizeof(*frame));
    esp_err_t ret = display_service_raw_frame_lock(session);
    if (ret != ESP_OK) {
        return ret;
    }
    frame->pixels = esp_lv_adapter_dummy_draw_get_free_buf(s_display.display);
    display_service_unlock();
    display_service_dummy_unlock();
    return frame->pixels != NULL ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t display_service_session_raw_frame_submit(display_service_session_handle_t session, void *frame_buffer)
{
    ESP_RETURN_ON_FALSE(frame_buffer != NULL, ESP_ERR_INVALID_ARG, TAG, "frame buffer missing");
    esp_err_t ret = display_service_raw_frame_lock(session);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_lv_adapter_dummy_draw_flush_buf(s_display.display, frame_buffer);
    display_service_unlock();
    display_service_dummy_unlock();
    return ret;
}

esp_err_t display_service_session_get_touch_snapshot(display_service_session_handle_t session,
                                                     display_service_touch_snapshot_t *snapshot)
{
    ESP_RETURN_ON_FALSE(snapshot != NULL, ESP_ERR_INVALID_ARG, TAG, "touch snapshot output missing");
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    if (!display_service_session_valid_unlocked(session)) {
        display_service_unlock();
        return ESP_ERR_INVALID_ARG;
    }
    if (s_display.touch == NULL) {
        display_service_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    *snapshot = s_display.touch_snapshot;
    display_service_unlock();
    return ESP_OK;
}

bool display_service_has_exclusive_session(void)
{
    return s_display.scene_owner != NULL || s_display.dummy_draw_enabled;
}

esp_err_t display_service_lock(void)
{
    return esp_lv_adapter_lock(1000);
}

void display_service_unlock(void)
{
    esp_lv_adapter_unlock();
}

esp_err_t display_service_add_touch_observer(display_service_touch_observer_cb_t cb,
                                             void *user_ctx,
                                             display_service_touch_observer_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(cb != NULL && ret_handle != NULL, ESP_ERR_INVALID_ARG, TAG, "touch observer args invalid");
    *ret_handle = DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID;
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    for (size_t i = 0; i < DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS; i++) {
        if (!s_display.touch_observers[i].active) {
            uint32_t generation = display_service_next_touch_observer_generation();
            s_display.touch_observers[i].cb = cb;
            s_display.touch_observers[i].user_ctx = user_ctx;
            s_display.touch_observers[i].generation = generation;
            s_display.touch_observers[i].active = true;
            *ret_handle = display_service_make_touch_observer_handle(i, generation);
            display_service_unlock();
            return ESP_OK;
        }
    }
    display_service_unlock();
    ESP_LOGE(TAG, "touch observer slots full");
    return ESP_ERR_NO_MEM;
}

esp_err_t display_service_remove_touch_observer(display_service_touch_observer_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle != DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID, ESP_ERR_INVALID_ARG, TAG, "touch observer handle invalid");
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    uint32_t raw_index = handle & DISPLAY_SERVICE_TOUCH_OBSERVER_INDEX_MASK;
    uint32_t generation = (handle >> 8) & DISPLAY_SERVICE_TOUCH_OBSERVER_GENERATION_MASK;
    if (raw_index == 0 || raw_index > DISPLAY_SERVICE_MAX_TOUCH_OBSERVERS) {
        display_service_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    display_service_touch_observer_t *observer = &s_display.touch_observers[raw_index - 1];
    if (!observer->active || observer->generation != generation) {
        display_service_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    observer->active = false;
    observer->cb = NULL;
    observer->user_ctx = NULL;
    display_service_unlock();
    return ESP_OK;
}

esp_err_t display_service_set_state_observer(display_service_state_observer_cb_t cb,
                                             void *user_ctx)
{
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    s_display.state_observer_cb = cb;
    s_display.state_observer_user_ctx = user_ctx;
    display_service_unlock();
    return ESP_OK;
}

esp_err_t display_service_set_default_screen(lv_obj_t *screen)
{
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    display_service_set_default_screen_locked(screen);
    display_service_unlock();
    return ESP_OK;
}

void display_service_set_default_screen_locked(lv_obj_t *screen)
{
    // Keep LVGL's refresh task on a live screen while the UI deletes its root.
    // The adapter owns and releases the initial blank screen with the display.
    if (!screen && s_display.display && s_display.idle_screen && s_display.default_screen &&
            lv_display_get_screen_active(s_display.display) == s_display.default_screen) {
        lv_screen_load(s_display.idle_screen);
    }
    s_display.default_screen = screen;
}

lv_obj_t *display_service_default_screen(void)
{
    return s_display.default_screen;
}

static esp_err_t display_service_scene_acquire_ex(const display_service_scene_config_t *config)
{
    bool acquired = false;

    ESP_RETURN_ON_FALSE(config != NULL && config->owner_ctx != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "scene owner missing");
    ESP_RETURN_ON_FALSE(s_display.started, ESP_ERR_INVALID_STATE, TAG, "service not started");
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    if (s_display.dummy_draw_enabled) {
        display_service_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_display.scene_owner != NULL && s_display.scene_owner != config->owner_ctx) {
        display_service_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_display.scene_owner == NULL) {
        acquired = true;
        s_display.scene_owner = config->owner_ctx;
        s_display.scene_flags = config->flags;
        strlcpy(s_display.scene_owner_name,
                (config->owner_name && config->owner_name[0]) ? config->owner_name : "scene",
                sizeof(s_display.scene_owner_name));
    } else {
        s_display.scene_flags = config->flags;
        strlcpy(s_display.scene_owner_name,
                (config->owner_name && config->owner_name[0]) ? config->owner_name : "scene",
                sizeof(s_display.scene_owner_name));
    }
    display_service_unlock();
    if (acquired) {
        display_service_notify_state_observer(DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_ENTERED);
    }
    return ESP_OK;
}

static esp_err_t display_service_scene_load_screen_locked(void *owner_ctx, lv_obj_t *screen)
{
    ESP_RETURN_ON_FALSE(owner_ctx != NULL, ESP_ERR_INVALID_ARG, TAG, "scene owner missing");
    ESP_RETURN_ON_FALSE(screen != NULL, ESP_ERR_INVALID_ARG, TAG, "scene screen missing");
    ESP_RETURN_ON_FALSE(s_display.started, ESP_ERR_INVALID_STATE, TAG, "service not started");
    ESP_RETURN_ON_FALSE(s_display.scene_owner == owner_ctx,
                        ESP_ERR_INVALID_STATE, TAG, "scene owner mismatch");

    lv_screen_load(screen);
    return ESP_OK;
}

static esp_err_t display_service_scene_load_screen(void *owner_ctx, lv_obj_t *screen)
{
    esp_err_t err;

    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    err = display_service_scene_load_screen_locked(owner_ctx, screen);
    display_service_unlock();
    return err;
}

static esp_err_t display_service_scene_release_internal(void *owner_ctx,
                                                        display_service_scene_cleanup_cb_t cleanup_cb,
                                                        void *cleanup_user_ctx)
{
    bool released = false;
    bool should_stop = false;

    ESP_RETURN_ON_FALSE(owner_ctx != NULL, ESP_ERR_INVALID_ARG, TAG, "scene owner missing");
    ESP_RETURN_ON_FALSE(s_display.started, ESP_ERR_INVALID_STATE, TAG, "service not started");
    ESP_RETURN_ON_ERROR(display_service_lock(), TAG, "lock failed");
    if (s_display.scene_owner == owner_ctx) {
        released = true;
        if ((s_display.scene_flags & DISPLAY_SERVICE_SCENE_FLAG_RESTORE_DEFAULT_ON_RELEASE) &&
                s_display.default_screen != NULL) {
            lv_screen_load(s_display.default_screen);
        }
        if (cleanup_cb != NULL) {
            cleanup_cb(owner_ctx, cleanup_user_ctx);
        }
        display_service_clear_scene_locked();
        should_stop = display_service_should_auto_stop_locked();
    }
    display_service_unlock();
    if (released) {
        display_service_notify_state_observer(DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_EXITED);
    }
    if (should_stop) {
        display_service_stop();
    }
    return ESP_OK;
}

static esp_err_t display_service_scene_release(void *owner_ctx)
{
    return display_service_scene_release_internal(owner_ctx, NULL, NULL);
}

static esp_err_t display_service_scene_release_with_cleanup(void *owner_ctx,
                                                            display_service_scene_cleanup_cb_t cleanup_cb,
                                                            void *cleanup_user_ctx)
{
    return display_service_scene_release_internal(owner_ctx, cleanup_cb, cleanup_user_ctx);
}

static esp_err_t display_service_enter_dummy_draw(const char *owner)
{
    esp_err_t ret;
    bool entered = false;

    ESP_RETURN_ON_FALSE(owner != NULL, ESP_ERR_INVALID_ARG, TAG, "dummy owner missing");
    ESP_RETURN_ON_ERROR(display_service_dummy_lock(), TAG, "dummy lock failed");
    ret = display_service_lock();
    if (ret != ESP_OK) {
        display_service_dummy_unlock();
        return ret;
    }
    if (!s_display.started || s_display.display == NULL) {
        display_service_unlock();
        display_service_dummy_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_display.scene_owner != NULL) {
        display_service_unlock();
        display_service_dummy_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_display.dummy_owner != NULL && !display_service_dummy_owner_matches(owner)) {
        display_service_unlock();
        display_service_dummy_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_display.dummy_draw_enabled) {
        display_service_unlock();
        display_service_dummy_unlock();
        return ESP_OK;
    }

    if (ret == ESP_OK) {
        ret = display_service_create_dummy_input_blocker_locked();
    }
#if DISPLAY_SERVICE_RAW_TE_ENABLED
    if (ret == ESP_OK) {
        ret = display_service_raw_te_start(s_display.raw_te);
    }
#endif
    if (ret == ESP_OK) {
        ret = esp_lv_adapter_set_dummy_draw(s_display.display, true);
    }
    if (ret == ESP_OK) {
        s_display.dummy_owner = owner;
        s_display.dummy_draw_enabled = true;
        entered = true;
        ESP_LOGI(TAG, "dummy draw entered: owner=%s", owner);
    } else {
#if DISPLAY_SERVICE_RAW_TE_ENABLED
        display_service_raw_te_stop(s_display.raw_te);
#endif
        display_service_delete_dummy_input_blocker_locked();
    }
    display_service_unlock();
    display_service_dummy_unlock();
    if (entered) {
        display_service_notify_state_observer(DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_ENTERED);
    }
    return ret;
}

static esp_err_t display_service_exit_dummy_draw(const char *owner)
{
    esp_err_t ret = ESP_OK;
    bool exited = false;
    bool should_stop = false;

    ESP_RETURN_ON_FALSE(owner != NULL, ESP_ERR_INVALID_ARG, TAG, "dummy owner missing");
    ESP_RETURN_ON_ERROR(display_service_dummy_lock(), TAG, "dummy lock failed");
    if (!s_display.dummy_draw_enabled) {
        display_service_dummy_unlock();
        return ESP_OK;
    }
    if (!display_service_dummy_owner_matches(owner)) {
        display_service_dummy_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    ret = display_service_lock();
    if (ret != ESP_OK) {
        display_service_dummy_unlock();
        return ret;
    }
    /* Restore visibility before releasing RAW ownership. */
    ret = s_display.panel ? esp_lcd_panel_disp_on_off(s_display.panel, true) : ESP_ERR_INVALID_STATE;
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "restore panel visibility failed: %s", esp_err_to_name(ret));
        ret = ESP_OK; /* Best effort: RAW ownership must still be released */
    }
    display_service_delete_dummy_input_blocker_locked();
    if (s_display.display != NULL) {
        ret = esp_lv_adapter_set_dummy_draw(s_display.display, false);
    }
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "dummy draw exited: owner=%s", owner);
#if DISPLAY_SERVICE_RAW_TE_ENABLED
        display_service_raw_te_stop(s_display.raw_te);
#endif
        heap_caps_free(s_display.raw_staging);
        s_display.raw_staging = NULL;
        s_display.raw_staging_bytes = 0;
        s_display.dummy_owner = NULL;
        s_display.dummy_draw_enabled = false;
        should_stop = display_service_should_auto_stop_locked();
        exited = true;
    }
    display_service_unlock();
    display_service_dummy_unlock();
    if (exited) {
        display_service_notify_state_observer(DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_EXITED);
    }
    if (should_stop) {
        display_service_stop();
    }
    return ret;
}

static void display_service_swap_rgb565(uint8_t *dst, const uint8_t *src, size_t pixels)
{
    if ((((uintptr_t)dst | (uintptr_t)src) & 3U) == 0) {
        /* Swap two pixels per aligned word, keeping their order unchanged. */
        uint32_t *dst32 = (uint32_t *)dst;
        const uint32_t *src32 = (const uint32_t *)src;
        for (size_t i = 0; i < pixels / 2; ++i) {
            uint32_t value = src32[i];
            dst32[i] = ((value & 0x00ff00ffU) << 8) | ((value & 0xff00ff00U) >> 8);
        }
        if (pixels & 1U) {
            size_t offset = (pixels - 1) * 2;
            dst[offset] = src[offset + 1];
            dst[offset + 1] = src[offset];
        }
        return;
    }
    if ((((uintptr_t)dst | (uintptr_t)src) & 1U) == 0) {
        uint16_t *dst16 = (uint16_t *)dst;
        const uint16_t *src16 = (const uint16_t *)src;
        for (size_t i = 0; i < pixels; ++i) {
            dst16[i] = __builtin_bswap16(src16[i]);
        }
        return;
    }
    for (size_t i = 0; i < pixels; ++i) {
        dst[2 * i] = src[2 * i + 1];
        dst[2 * i + 1] = src[2 * i];
    }
}

static esp_err_t display_service_dummy_draw_blit_staged_locked(int x_start, int y_start, int x_end, int y_end,
                                                               const void *frame_buffer, size_t stride_bytes, bool wait)
{
    ESP_RETURN_ON_FALSE(wait, ESP_ERR_NOT_SUPPORTED, TAG, "staged RAW blit requires wait=true");
    ESP_RETURN_ON_FALSE(x_start >= 0 && y_start >= 0 && x_end > x_start && y_end > y_start &&
                        x_end <= s_display.info.width && y_end <= s_display.info.height,
                        ESP_ERR_INVALID_ARG, TAG, "staged RAW blit area invalid");
    const int width = x_end - x_start, height = y_end - y_start;
    const size_t bytes_per_pixel = s_display.info.bits_per_pixel / 8;
    ESP_RETURN_ON_FALSE(bytes_per_pixel == 2 || bytes_per_pixel == 3, ESP_ERR_NOT_SUPPORTED, TAG, "RAW pixel format unsupported");
    const size_t row_bytes = (size_t)width * bytes_per_pixel;
    if (stride_bytes == 0) {
        stride_bytes = row_bytes;
    }
    ESP_RETURN_ON_FALSE(stride_bytes >= row_bytes && (size_t)(height - 1) <= (SIZE_MAX - row_bytes) / stride_bytes,
                        ESP_ERR_INVALID_ARG, TAG, "RAW stride invalid");
    const size_t min_rows = s_display.info.raw_y_alignment > 0 ? s_display.info.raw_y_alignment : 1;
    const size_t min_bytes = row_bytes * min_rows;
    if (s_display.raw_staging_bytes < min_bytes) {
        size_t capacity = min_bytes > DISPLAY_SERVICE_RAW_STAGING_BYTES ? min_bytes : DISPLAY_SERVICE_RAW_STAGING_BYTES;
        const size_t minimum = min_bytes > DISPLAY_SERVICE_RAW_STAGING_MIN_BYTES ? min_bytes : DISPLAY_SERVICE_RAW_STAGING_MIN_BYTES;
        uint8_t *strip = NULL;
        /* Prefer a smaller DMA buffer to copying through PSRAM. Reuse it for every rectangle. */
        for (;;) {
            strip = heap_caps_aligned_alloc(16, capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            if (strip != NULL || capacity <= minimum) {
                break;
            }
            capacity = capacity / 2 < minimum ? minimum : capacity / 2;
        }
        if (strip == NULL) {
            capacity = min_bytes > DISPLAY_SERVICE_RAW_STAGING_BYTES ? min_bytes : DISPLAY_SERVICE_RAW_STAGING_BYTES;
            ESP_LOGW(TAG, "internal DMA staging unavailable, using %u bytes in PSRAM", (unsigned)capacity);
            strip = heap_caps_aligned_alloc(16, capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        } else {
            ESP_LOGI(TAG, "RAW DMA staging: %u bytes", (unsigned)capacity);
        }
        ESP_RETURN_ON_FALSE(strip != NULL, ESP_ERR_NO_MEM, TAG, "RAW staging allocation failed: %u bytes", (unsigned)capacity);
        heap_caps_free(s_display.raw_staging);
        s_display.raw_staging = strip;
        s_display.raw_staging_bytes = capacity;
    }
    int rows_per_chunk = s_display.raw_staging_bytes / min_bytes * min_rows;
    if (rows_per_chunk > height) {
        rows_per_chunk = height;
    }
    const uint8_t *source = frame_buffer;
    for (int row = 0; row < height; row += rows_per_chunk) {
        const int rows = height - row < rows_per_chunk ? height - row : rows_per_chunk;
        if (stride_bytes == row_bytes) {
            const uint8_t *src = source + (size_t)row * row_bytes;
            size_t chunk_bytes = (size_t)rows * row_bytes;
            if (s_display.raw_rgb565_swap) {
                display_service_swap_rgb565(s_display.raw_staging, src, chunk_bytes / 2);
            } else {
                memcpy(s_display.raw_staging, src, chunk_bytes);
            }
        } else {
            for (int i = 0; i < rows; ++i) {
                const uint8_t *src = source + (size_t)(row + i) * stride_bytes;
                uint8_t *dst = s_display.raw_staging + (size_t)i * row_bytes;
                if (s_display.raw_rgb565_swap) {
                    display_service_swap_rgb565(dst, src, width);
                } else {
                    memcpy(dst, src, row_bytes);
                }
            }
        }
#if DISPLAY_SERVICE_RAW_TE_ENABLED
        if (s_display.raw_te != NULL) {
            ESP_RETURN_ON_ERROR(display_service_raw_te_wait(s_display.raw_te, y_start + row,
                                                            y_start + row + rows, row_bytes * (size_t)rows),
                                TAG, "RAW transfer missed scan window");
        }
#endif
        esp_err_t err = esp_lv_adapter_dummy_draw_blit(s_display.display, x_start, y_start + row, x_end, y_start + row + rows,
                                                       s_display.raw_staging, true);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t display_service_dummy_draw_blit(const char *owner, const display_service_raw_blit_t *blit)
{
    esp_err_t ret;
    const int x_start = blit->x_start, y_start = blit->y_start;
    const int x_end = blit->x_end, y_end = blit->y_end;

    ESP_RETURN_ON_FALSE(owner != NULL, ESP_ERR_INVALID_ARG, TAG, "dummy owner missing");
    ESP_RETURN_ON_FALSE(blit->frame_buffer != NULL, ESP_ERR_INVALID_ARG, TAG, "frame buffer missing");
    ESP_RETURN_ON_ERROR(display_service_dummy_lock(), TAG, "dummy lock failed");
    ret = display_service_lock();
    if (ret != ESP_OK) {
        display_service_dummy_unlock();
        return ret;
    }
    if (!s_display.dummy_draw_enabled || !display_service_dummy_owner_matches(owner) ||
            s_display.display == NULL) {
        ret = ESP_ERR_INVALID_STATE;
    } else if (x_start < 0 || y_start < 0 || x_end <= x_start || y_end <= y_start ||
               x_end > s_display.info.width || y_end > s_display.info.height ||
               (s_display.info.bits_per_pixel != 16 && s_display.info.bits_per_pixel != 24)) {
        ret = ESP_ERR_INVALID_ARG;
    }
    /* Transfer under the RAW lock only: holding the LVGL lock for a whole frame would stall touch input and
     * the UI task. Stopping takes the RAW lock first. */
    display_service_unlock();
    if (ret == ESP_OK) {
        size_t stride_bytes = blit->stride_bytes;
        const size_t row_bytes = (size_t)(x_end - x_start) * (s_display.info.bits_per_pixel / 8);
        if (stride_bytes == 0) {
            stride_bytes = row_bytes;
        }
        const uint8_t x_mask = s_display.info.raw_x_alignment > 1 ? s_display.info.raw_x_alignment - 1 : 0;
        const uint8_t y_mask = s_display.info.raw_y_alignment > 1 ? s_display.info.raw_y_alignment - 1 : 0;
        if (((x_start | x_end) & x_mask) || ((y_start | y_end) & y_mask)) {
            display_service_dummy_unlock();
            return ESP_ERR_INVALID_ARG;
        }
#if DISPLAY_SERVICE_RAW_TE_ENABLED
        if (blit->starts_frame && s_display.raw_te != NULL) {
            display_service_raw_te_begin_frame(s_display.raw_te);
        }
#endif
        if (s_display.raw_rgb565_swap || stride_bytes != row_bytes) {
            ret = display_service_dummy_draw_blit_staged_locked(x_start, y_start, x_end, y_end, blit->frame_buffer, stride_bytes, blit->wait);
        } else {
#if DISPLAY_SERVICE_RAW_TE_ENABLED
            if (s_display.raw_te != NULL) {
                ret = display_service_raw_te_wait(s_display.raw_te, y_start, y_end, row_bytes * (size_t)(y_end - y_start));
            }
#endif
            if (ret == ESP_OK) {
                ret = esp_lv_adapter_dummy_draw_blit(s_display.display, x_start, y_start, x_end, y_end, blit->frame_buffer, blit->wait);
            }
        }
    }
    display_service_dummy_unlock();
    return ret;
}
