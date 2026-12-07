/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Display service startup configuration
 *
 *        Zero fields fall back to internal defaults.
 */
typedef struct {
    uint32_t buffer_lines;   /*!< LVGL draw buffer height in lines (0 uses default) */
    uint32_t tick_ms;        /*!< LVGL tick period in milliseconds (0 uses default) */
    uint32_t task_period_ms; /*!< Maximum LVGL task sleep period in milliseconds (0 uses default) */
} display_service_config_t;

/**
 * @brief Display service session handle
 *
 *        Coordinates shared LVGL, exclusive LVGL, and exclusive raw panel access across
 *        system UI and applications.
 */
typedef struct display_service_session_t *display_service_session_handle_t;

/**
 * @brief Physical LCD panel bus interface type
 */
typedef enum {
    DISPLAY_SERVICE_PANEL_INTERFACE_SPI = 0, /*!< SPI panel interface */
    DISPLAY_SERVICE_PANEL_INTERFACE_I80,     /*!< Intel 8080 parallel interface */
    DISPLAY_SERVICE_PANEL_INTERFACE_RGB,     /*!< RGB parallel interface */
    DISPLAY_SERVICE_PANEL_INTERFACE_DSI,     /*!< MIPI DSI interface */
    DISPLAY_SERVICE_PANEL_INTERFACE_PARLIO,  /*!< Parallel IO interface */
} display_service_panel_interface_t;

/**
 * @brief Immutable display hardware properties
 */
typedef struct {
    uint16_t width;                                   /*!< Panel width in pixels */
    uint16_t height;                                  /*!< Panel height in pixels */
    uint32_t bits_per_pixel;                          /*!< Panel color depth in bits per pixel */
    display_service_panel_interface_t panel_interface; /*!< Panel bus interface type */
    bool touch_available;                             /*!< True if a touch controller is attached */
    uint8_t raw_frame_count;                          /*!< Switchable panel framebuffers offered by
                                                           display_service_session_raw_frame_acquire(), 0 if none */
} display_service_info_t;

/**
 * @brief Presentation ownership mode for a display session
 */
typedef enum {
    DISPLAY_SERVICE_MODE_SHARED_LVGL = 0, /*!< Shared LVGL access without exclusive scene ownership */
    DISPLAY_SERVICE_MODE_EXCLUSIVE_LVGL,  /*!< Exclusive LVGL scene ownership */
    DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,   /*!< Exclusive raw panel blitting (LVGL dummy draw mode) */
} display_service_mode_t;

/**
 * @brief Optional behavior flags for a display session
 */
typedef enum {
    DISPLAY_SERVICE_SESSION_FLAG_RESTORE_DEFAULT_ON_RELEASE = 1 << 0, /*!< Reload default screen when an exclusive LVGL session closes */
    DISPLAY_SERVICE_SESSION_FLAG_ALLOW_SYSTEM_OVERLAY       = 1 << 1, /*!< Allow system overlays while this exclusive session is active */
} display_service_session_flags_t;

/**
 * @brief Session cleanup callback invoked while closing a session
 *
 *        For exclusive LVGL sessions, invoked while holding the display lock.
 *
 * @param[in] session   Session being closed
 * @param[in] user_ctx  Opaque context registered in display_service_session_config_t
 */
typedef void (*display_service_session_cleanup_cb_t)(display_service_session_handle_t session, void *user_ctx);

/**
 * @brief Non-blocking exit request callback triggered by the system exit gesture
 *
 * @note Invoked from the touch read callback while holding the LVGL lock. Must not block.
 *
 * @param[in] session   Active exclusive session requested to exit
 * @param[in] user_ctx  Opaque context registered in display_service_session_config_t
 */
typedef void (*display_service_session_exit_request_cb_t)(display_service_session_handle_t session, void *user_ctx);

/**
 * @brief Configuration for opening a display service session
 */
typedef struct {
    const char *owner_name;                                    /*!< Stable, non-empty name used for diagnostics and ownership checks */
    display_service_mode_t mode;                               /*!< Shared LVGL or exclusive LVGL/RAW presentation mode */
    uint32_t flags;                                            /*!< Bitwise OR of display_service_session_flags_t values */
    display_service_config_t display_config;                   /*!< Service settings used if this session starts the display service */
    display_service_session_cleanup_cb_t cleanup_cb;           /*!< Optional cleanup callback invoked while the session is closing */
    display_service_session_exit_request_cb_t exit_request_cb; /*!< Optional non-blocking request to exit an exclusive session */
    void *user_ctx;                                            /*!< Opaque context passed unchanged to both session callbacks */
} display_service_session_config_t;

/**
 * @brief Rectangular raw blit descriptor for exclusive RAW sessions
 */
typedef struct {
    int x_start;              /*!< Inclusive left pixel coordinate */
    int y_start;              /*!< Inclusive top pixel coordinate */
    int x_end;                /*!< Exclusive right pixel coordinate */
    int y_end;                /*!< Exclusive bottom pixel coordinate */
    const void *frame_buffer; /*!< Pointer to top-left pixel of the source rectangle */
    size_t stride_bytes;      /*!< Source row stride in bytes; 0 means tightly packed rows */
    bool wait;                /*!< Wait for panel transfer completion; must be true when staging is needed */
} display_service_raw_blit_t;

/**
 * @brief Maximum stored length of a session owner name, including NUL terminator
 */
#define DISPLAY_SERVICE_OWNER_NAME_LEN 32

/**
 * @brief Maximum number of touch points reported in a snapshot; extra controller points are dropped
 */
#define DISPLAY_SERVICE_TOUCH_MAX_POINTS 5

/**
 * @brief Single touch contact point
 */
typedef struct {
    uint8_t id; /*!< Touch controller track ID */
    int32_t x;  /*!< X coordinate in display pixels */
    int32_t y;  /*!< Y coordinate in display pixels */
} display_service_touch_point_t;

/**
 * @brief Snapshot of active touch contact points
 */
typedef struct {
    uint8_t count;                                                   /*!< Number of valid entries in points */
    display_service_touch_point_t points[DISPLAY_SERVICE_TOUCH_MAX_POINTS]; /*!< Active touch points */
} display_service_touch_snapshot_t;

/**
 * @brief Touch observer callback invoked on each touch sample
 *
 * @note Invoked from the LVGL task while holding the LVGL lock.
 *
 * @param[in] snapshot  Latest touch point snapshot
 * @param[in] user_ctx  Opaque context registered with display_service_add_touch_observer()
 */
typedef void (*display_service_touch_observer_cb_t)(const display_service_touch_snapshot_t *snapshot,
                                                    void *user_ctx);

/**
 * @brief Opaque handle identifying a registered touch observer
 */
typedef uint32_t display_service_touch_observer_handle_t;

/**
 * @brief Sentinel value representing an invalid touch observer handle
 */
#define DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID 0

/**
 * @brief Exclusive session transition events
 */
typedef enum {
    DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_ENTERED = 0, /*!< Exclusive LVGL session started */
    DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_LVGL_EXITED,      /*!< Exclusive LVGL session ended */
    DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_ENTERED,      /*!< Exclusive RAW session started */
    DISPLAY_SERVICE_STATE_EVENT_EXCLUSIVE_RAW_EXITED,       /*!< Exclusive RAW session ended */
} display_service_state_event_t;

/**
 * @brief State observer callback notified when exclusive display modes enter or exit
 *
 * @param[in] event     Exclusive session state transition event
 * @param[in] user_ctx  Opaque context registered with display_service_set_state_observer()
 */
typedef void (*display_service_state_observer_cb_t)(display_service_state_event_t event,
                                                    void *user_ctx);

/**
 * @brief Start the display service and LVGL adapter
 *
 *        Idempotent when already started. Rolls back partial initialization on error.
 *
 * @param[in] config  Optional service configuration, or NULL for defaults
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_NOT_SUPPORTED  Board LCD support is disabled
 *       - ESP_ERR_INVALID_ARG    buffer_lines is outside [1, panel height]
 *       - ESP_ERR_INVALID_STATE  Board display handle or config is invalid
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Failed to register display or touch input with LVGL adapter
 *       - Others                 Error from board manager or esp_lv_adapter
 */
esp_err_t display_service_start(const display_service_config_t *config);

/**
 * @brief Stop the display service and release all adapter and staging resources
 */
void display_service_stop(void);

/**
 * @brief Check whether the display service is currently started
 *
 * @return
 *       - true   Display service is running
 *       - false  Display service is stopped
 */
bool display_service_is_started(void);

/**
 * @brief Open a display service session
 *
 *        Starts the display service automatically if it is not yet running.
 *
 * @param[in]  config       Session configuration
 * @param[out] ret_session  Opened session handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or ret_session is NULL, owner_name is NULL or empty, or invalid mode
 *       - ESP_ERR_NO_MEM         Session or client slots exhausted
 *       - ESP_ERR_INVALID_STATE  Another exclusive session is already active
 *       - Others                 Error from display_service_start(), lock, or exclusive mode setup
 */
esp_err_t display_service_open(const display_service_session_config_t *config,
                               display_service_session_handle_t *ret_session);

/**
 * @brief Close a display service session
 *
 *        Automatically stops the display service when the last session closes.
 *
 * @param[in] session  Session handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session is NULL or not an active session
 *       - ESP_ERR_INVALID_STATE  Exclusive ownership mismatch or service not started
 *       - Others                 Error from lock or exclusive mode teardown
 */
esp_err_t display_service_close(display_service_session_handle_t session);

/**
 * @brief Check whether a session handle refers to a currently active session
 *
 * @param[in] session  Session handle
 *
 * @return
 *       - true   Session handle is valid and active
 *       - false  Otherwise
 */
bool display_service_session_is_valid(display_service_session_handle_t session);

/**
 * @brief Load an LVGL screen for an exclusive LVGL session
 *
 *        Acquires and releases the display lock internally.
 *
 * @param[in] session  Exclusive LVGL session handle
 * @param[in] screen   LVGL screen object to load
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session is invalid or screen is NULL
 *       - ESP_ERR_INVALID_STATE  Session is not exclusive LVGL, service not started, or owner mismatch
 *       - Others                 Error from display_service_lock()
 */
esp_err_t display_service_session_load_screen(display_service_session_handle_t session, lv_obj_t *screen);

/**
 * @brief Load an LVGL screen for an exclusive LVGL session while holding the display lock
 *
 * @note Caller must hold display_service_lock().
 *
 * @param[in] session  Exclusive LVGL session handle
 * @param[in] screen   LVGL screen object to load
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session is invalid or screen is NULL
 *       - ESP_ERR_INVALID_STATE  Session is not exclusive LVGL, service not started, or owner mismatch
 */
esp_err_t display_service_session_load_screen_locked(display_service_session_handle_t session, lv_obj_t *screen);

/**
 * @brief Get the underlying LVGL display object for a valid session
 *
 * @param[in] session  Session handle
 *
 * @return LVGL display pointer, or NULL if session is invalid
 */
lv_display_t *display_service_session_display(display_service_session_handle_t session);

/**
 * @brief Copy hardware display information for a valid session
 *
 * @param[in]  session  Session handle
 * @param[out] info     Hardware display properties
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  info is NULL or session is invalid
 *       - Others               Error from display_service_lock()
 */
esp_err_t display_service_session_get_info(display_service_session_handle_t session, display_service_info_t *info);

/**
 * @brief Blit a raw pixel rectangle to the panel for an exclusive RAW session
 *
 * @param[in] session  Exclusive RAW session handle
 * @param[in] blit     Blit rectangle, buffer, stride and sync options
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid session, blit, frame_buffer, bounds, stride, or bpp
 *       - ESP_ERR_INVALID_STATE  Session is not exclusive RAW, owner mismatch, or RAW mode suspended
 *       - ESP_ERR_NOT_SUPPORTED  Staged blit requested with wait=false, or unsupported pixel depth
 *       - ESP_ERR_NO_MEM         Failed to allocate RAW staging buffer
 *       - ESP_ERR_TIMEOUT        Timed out waiting for RAW lock
 *       - Others                 Error from display_service_lock() or esp_lv_adapter_dummy_draw_blit()
 */
esp_err_t display_service_session_raw_blit(display_service_session_handle_t session,
                                           const display_service_raw_blit_t *blit);

/**
 * @brief Panel framebuffer lent to an exclusive RAW session
 */
typedef struct {
    void *pixels;        /*!< Writable panel-sized framebuffer, tightly packed in the RAW pixel layout */
    uint32_t generation; /*!< Changes whenever RAW mode is suspended */
} display_service_raw_frame_t;

/**
 * @brief Borrow the panel's writable framebuffer for an exclusive RAW session
 *
 * Offered when display_service_info_t::raw_frame_count is nonzero: unrotated panels that scan out of several
 * switchable framebuffers in the RAW pixel layout. The buffer is owned by the display service and holds one of
 * the earlier frames, unless the generation differs from the previous acquire: then RAW mode was suspended,
 * others drew into the panel buffers and their content is unknown. The borrow ends at the next submit or when
 * the session closes. A suspend does not wait for it, so a frame drawn across a suspend may mix with the
 * overlay; submitting it after the resume is allowed, and the changed generation tells the caller to redraw.
 *
 * @param[in]  session  Exclusive RAW session handle
 * @param[out] frame    Lent framebuffer and generation; pixels is NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid session or frame is NULL
 *       - ESP_ERR_INVALID_STATE  Session is not exclusive RAW, owner mismatch, or RAW mode suspended
 *       - ESP_ERR_NOT_SUPPORTED  The panel has no switchable framebuffers or needs pixel conversion
 *       - ESP_ERR_TIMEOUT        Timed out waiting for RAW lock
 */
esp_err_t display_service_session_raw_frame_acquire(display_service_session_handle_t session,
                                                    display_service_raw_frame_t *frame);

/**
 * @brief Show a framebuffer obtained from display_service_session_raw_frame_acquire()
 *
 * Queues frame_buffer for the next panel switch and blocks until another framebuffer is free for drawing;
 * with three framebuffers that is normally immediate.
 *
 * @param[in] session       Exclusive RAW session handle
 * @param[in] frame_buffer  Pixels of the latest acquired frame
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid session or buffer
 *       - ESP_ERR_INVALID_STATE  Session is not exclusive RAW, owner mismatch, or RAW mode suspended
 *       - ESP_ERR_NOT_SUPPORTED  The panel has no switchable framebuffers or needs pixel conversion
 *       - Others                 Error from esp_lv_adapter_dummy_draw_flush_buf()
 */
esp_err_t display_service_session_raw_frame_submit(display_service_session_handle_t session, void *frame_buffer);

/**
 * @brief Check whether an exclusive RAW session can draw right now
 *
 * RAW drawing is refused while a system overlay suspends it; poll this after a RAW call fails with
 * ESP_ERR_INVALID_STATE to learn when drawing resumes.
 *
 * @param[in] session  Exclusive RAW session handle
 *
 * @return
 *       - true   The session owns RAW mode and it is not suspended
 *       - false  Invalid or non-RAW session, suspended RAW mode, or the display lock is unavailable
 */
bool display_service_session_raw_ready(display_service_session_handle_t session);

/**
 * @brief Copy the latest touch point snapshot for a valid session
 *
 * @param[in]  session   Session handle
 * @param[out] snapshot  Latest touch snapshot
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    snapshot is NULL or session is invalid
 *       - ESP_ERR_NOT_SUPPORTED  No touch controller is attached
 *       - Others                 Error from display_service_lock()
 */
esp_err_t display_service_session_get_touch_snapshot(display_service_session_handle_t session,
                                                     display_service_touch_snapshot_t *snapshot);

/**
 * @brief Check whether any exclusive LVGL or RAW session is currently active
 *
 * @return
 *       - true   An exclusive session is active
 *       - false  No exclusive session is active
 */
bool display_service_has_exclusive_session(void);

/**
 * @brief Check whether system overlays are permitted over the current exclusive session
 *
 * @return
 *       - true   No exclusive LVGL session is active, or it set DISPLAY_SERVICE_SESSION_FLAG_ALLOW_SYSTEM_OVERLAY
 *       - false  An exclusive LVGL session disallows system overlays
 */
bool display_service_exclusive_allows_system_overlay(void);

/**
 * @brief Acquire the LVGL display service lock (1000 ms timeout)
 *
 * @return
 *       - ESP_OK  Lock acquired
 *       - Others  Error from esp_lv_adapter_lock()
 */
esp_err_t display_service_lock(void);

/**
 * @brief Release the LVGL display service lock
 */
void display_service_unlock(void);

/**
 * @brief Register an independent touch observer callback
 *
 *        Unregister using display_service_remove_touch_observer() with the returned handle.
 *
 * @param[in]  cb          Observer callback
 * @param[in]  user_ctx    Opaque context passed to cb
 * @param[out] ret_handle  Handle identifying this observer registration
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  cb or ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Touch observer slots are full
 *       - Others               Error from display_service_lock()
 */
esp_err_t display_service_add_touch_observer(display_service_touch_observer_cb_t cb,
                                             void *user_ctx,
                                             display_service_touch_observer_handle_t *ret_handle);

/**
 * @brief Unregister a previously added touch observer
 *
 * @param[in] handle  Observer handle returned by display_service_add_touch_observer()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is DISPLAY_SERVICE_TOUCH_OBSERVER_INVALID
 *       - ESP_ERR_NOT_FOUND    Handle does not match an active observer
 *       - Others               Error from display_service_lock()
 */
esp_err_t display_service_remove_touch_observer(display_service_touch_observer_handle_t handle);

/**
 * @brief Set or clear the exclusive-mode state transition observer
 *
 * @param[in] cb        State observer callback, or NULL to clear
 * @param[in] user_ctx  Opaque context passed to cb
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from display_service_lock()
 */
esp_err_t display_service_set_state_observer(display_service_state_observer_cb_t cb,
                                             void *user_ctx);

/**
 * @brief Set or clear the default LVGL screen restored when exclusive sessions exit
 *
 *        Acquires and releases the display lock internally.
 *
 * @param[in] screen  Default LVGL screen, or NULL to clear
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from display_service_lock()
 */
esp_err_t display_service_set_default_screen(lv_obj_t *screen);

/**
 * @brief Set or clear the default LVGL screen while holding the display lock
 *
 *        Switches the display to an internal idle screen when clearing the active default
 *        screen so LVGL stays on a live screen while the caller deletes its root.
 *
 * @note Caller must hold display_service_lock().
 *
 * @param[in] screen  Default LVGL screen, or NULL to clear
 */
void display_service_set_default_screen_locked(lv_obj_t *screen);

/**
 * @brief Get the currently registered default LVGL screen
 *
 * @return Default LVGL screen pointer, or NULL if none is set
 */
lv_obj_t *display_service_default_screen(void);

/**
 * @brief Temporarily suspend exclusive RAW mode so LVGL overlays can render
 *
 * @note Caller must hold display_service_lock().
 */
void display_service_exclusive_raw_suspend_locked(void);

/**
 * @brief Resume a previously suspended exclusive RAW session
 *
 * @note Caller must hold display_service_lock().
 */
void display_service_exclusive_raw_resume_locked(void);

#ifdef __cplusplus
}
#endif
