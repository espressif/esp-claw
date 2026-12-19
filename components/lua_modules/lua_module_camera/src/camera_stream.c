/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "camera_internal.h"
#include "claw_lua_hw.h"
#include "esp_log.h"
#include "esp_video_device.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "camera_stream";

typedef enum {
    SLOT_FREE = 0,
    SLOT_DRIVER,
    SLOT_READY,
    SLOT_BORROWED,
    SLOT_RETURN_PENDING,
} camera_slot_state_t;

typedef struct {
    camera_slot_state_t state;
    struct v4l2_buffer vbuf;
    uint8_t *ptr;
    size_t bytes;
    int64_t timestamp_us;
} camera_slot_t;

struct camera_stream {
    atomic_uint refs;
    SemaphoreHandle_t state_lock;
    StaticSemaphore_t state_lock_buf;
    SemaphoreHandle_t ctrl_lock;
    StaticSemaphore_t ctrl_lock_buf;
    /* Serializes QBUF / STREAMOFF / REQBUFS(0); DQBUF never holds io_lock so release_frame requeues immediately. */
    SemaphoreHandle_t io_lock;
    StaticSemaphore_t io_lock_buf;
    SemaphoreHandle_t pump_sem;
    StaticSemaphore_t pump_sem_buf;
    SemaphoreHandle_t pump_start_sem;
    StaticSemaphore_t pump_start_sem_buf;
    SemaphoreHandle_t pump_done_sem;
    StaticSemaphore_t pump_done_sem_buf;

    char path[CAMERA_DEV_PATH_MAX];
    bool path_reserved;
    claw_lua_hw_lease_t hw_lease;
    int fd;

    camera_open_cfg_t cfg;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t fps;
    uint32_t buffer_count;

    uint8_t *buffers[CAMERA_MAX_BUFFERS];
    size_t buffer_lengths[CAMERA_MAX_BUFFERS];
    camera_slot_t slots[CAMERA_MAX_BUFFERS];
    uint32_t ready_ring[CAMERA_MAX_BUFFERS];
    uint32_t ready_head;
    uint32_t ready_tail;
    uint32_t ready_count;
    uint32_t driver_count;
    uint32_t borrowed_count;

    camera_ctrl_desc_t controls[CAMERA_MAX_CONTROLS];
    uint32_t control_count;

    camera_state_t state;
    bool pump_running;
    bool pump_task_alive;
    bool pump_stop_req;
    bool pump_start_ok;
    uint32_t settled_count;
    camera_err_t start_err;
    camera_err_t fault_err;
    camera_stream_stats_t stats;
    claw_lua_wait_node_t *waiters;
};

static claw_lua_hw_once_mutex_t s_streams_once;
static char s_reserved_paths[CAMERA_MAX_ACTIVE_STREAMS][CAMERA_DEV_PATH_MAX];

static SemaphoreHandle_t active_streams_lock(void)
{
    return claw_lua_hw_once_mutex(&s_streams_once);
}

bool camera_path_acquire(const char *dev_path, camera_err_t *err)
{
    if (dev_path == NULL || dev_path[0] == '\0' || strlen(dev_path) >= CAMERA_DEV_PATH_MAX) {
        camera_err_set(err, CAM_ERR_NOT_FOUND, "invalid camera device path");
        return false;
    }
    SemaphoreHandle_t lock = active_streams_lock();
    if (lock == NULL) {
        camera_err_set(err, CAM_ERR_NO_MEM, "cannot allocate active stream lock");
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    int free_idx = -1;
    for (int i = 0; i < (int)CAMERA_MAX_ACTIVE_STREAMS; ++i) {
        if (s_reserved_paths[i][0] == '\0') {
            if (free_idx < 0) {
                free_idx = i;
            }
        } else if (strcmp(s_reserved_paths[i], dev_path) == 0) {
            xSemaphoreGive(lock);
            camera_err_set(err, CAM_ERR_BUSY, "camera %s is busy", dev_path);
            return false;
        }
    }
    if (free_idx < 0) {
        xSemaphoreGive(lock);
        camera_err_set(err, CAM_ERR_BUSY, "maximum active camera streams reached");
        return false;
    }
    strlcpy(s_reserved_paths[free_idx], dev_path, sizeof(s_reserved_paths[free_idx]));
    xSemaphoreGive(lock);
    return true;
}

void camera_path_release(const char *dev_path)
{
    SemaphoreHandle_t lock = active_streams_lock();
    if (lock == NULL || dev_path == NULL || dev_path[0] == '\0') {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    for (size_t i = 0; i < CAMERA_MAX_ACTIVE_STREAMS; ++i) {
        if (s_reserved_paths[i][0] != '\0' && strcmp(s_reserved_paths[i], dev_path) == 0) {
            s_reserved_paths[i][0] = '\0';
        }
    }
    xSemaphoreGive(lock);
}

static void wake_waiters_locked(camera_stream_t *s)
{
    for (claw_lua_wait_node_t *node = s->waiters; node != NULL; node = node->next) {
        claw_lua_waker_wake(node->waker);
    }
}

static bool qbuf_index(int fd, uint32_t idx, camera_err_t *err)
{
    struct v4l2_buffer vbuf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
        .index = idx,
    };
    return camera_v4l2_qbuf(fd, &vbuf, err);
}

static void fail_stream_from_pump(camera_stream_t *s, const camera_err_t *err)
{
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    if (!s->pump_stop_req) {
        s->stats.errors++;
        if (err != NULL && err->code != CAM_ERR_OK) {
            s->fault_err = *err;
        } else {
            camera_err_set(&s->fault_err, CAM_ERR_DRIVER, "camera stream failure");
        }
        if (s->state == CAMERA_STATE_STREAMING) {
            s->state = CAMERA_STATE_FAULTED;
        }
        wake_waiters_locked(s);
    }
    xSemaphoreGive(s->state_lock);
}

static bool process_pending_returns(camera_stream_t *s)
{
    xSemaphoreTake(s->io_lock, portMAX_DELAY);
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    if (s->pump_stop_req) {
        xSemaphoreGive(s->state_lock);
        xSemaphoreGive(s->io_lock);
        return false;
    }
    uint32_t ret_idxs[CAMERA_MAX_BUFFERS];
    uint32_t ret_n = 0;
    for (uint32_t i = 0; i < s->buffer_count; ++i) {
        if (s->slots[i].state == SLOT_RETURN_PENDING) {
            ret_idxs[ret_n++] = i;
        }
    }
    xSemaphoreGive(s->state_lock);

    for (uint32_t k = 0; k < ret_n; ++k) {
        uint32_t idx = ret_idxs[k];
        camera_err_t qerr = {0};
        if (!qbuf_index(s->fd, idx, &qerr)) {
            xSemaphoreGive(s->io_lock);
            fail_stream_from_pump(s, &qerr);
            return false;
        }
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        if (s->slots[idx].state == SLOT_RETURN_PENDING) {
            s->slots[idx].state = SLOT_DRIVER;
            s->driver_count++;
        }
        xSemaphoreGive(s->state_lock);
    }
    xSemaphoreGive(s->io_lock);
    return true;
}

static bool validate_dequeued_vbuf(camera_stream_t *s, const struct v4l2_buffer *vbuf)
{
    if ((vbuf->flags & V4L2_BUF_FLAG_DONE) == 0 || (vbuf->flags & V4L2_BUF_FLAG_ERROR) != 0) {
        return false;
    }
    if (vbuf->index >= s->buffer_count) {
        return false;
    }
    if (vbuf->bytesused == 0 || vbuf->bytesused > s->buffer_lengths[vbuf->index]) {
        return false;
    }
    return true;
}

static void camera_pump_task(void *arg)
{
    camera_stream_t *s = (camera_stream_t *)arg;

    xSemaphoreTake(s->io_lock, portMAX_DELAY);
    bool start_ok = camera_v4l2_set_dqbuf_timeout(s->fd, CAMERA_PUMP_SLICE_MS, &s->start_err) &&
                    camera_v4l2_streamon(s->fd, &s->start_err);
    xSemaphoreGive(s->io_lock);
    s->pump_start_ok = start_ok;
    xSemaphoreGive(s->pump_start_sem);
    if (!start_ok) {
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        s->pump_running = false;
        xSemaphoreGive(s->state_lock);
        SemaphoreHandle_t done = s->pump_done_sem;
        xSemaphoreGive(done);
        camera_stream_unref(s);
        vTaskDelete(NULL);
        return;
    }

    while (true) {
        if (!process_pending_returns(s)) {
            break;
        }

        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        bool stop_now = s->pump_stop_req;
        uint32_t drv_cnt = s->driver_count;
        xSemaphoreGive(s->state_lock);
        if (stop_now) {
            break;
        }
        if (drv_cnt == 0) {
            /* All buffers are READY or BORROWED; sleep until a consumer returns a slot or stop is requested. */
            xSemaphoreTake(s->pump_sem, pdMS_TO_TICKS(CAMERA_PUMP_SLICE_MS));
            continue;
        }

        struct v4l2_buffer vbuf = {0};
        camera_err_t dqerr = {0};
        esp_err_t dq_rc = camera_v4l2_dqbuf(s->fd, &vbuf, &dqerr);
        if (dq_rc == ESP_ERR_TIMEOUT) {
            continue;
        }
        if (dq_rc != ESP_OK) {
            xSemaphoreTake(s->state_lock, portMAX_DELAY);
            bool stopping = s->pump_stop_req;
            xSemaphoreGive(s->state_lock);
            if (stopping) {
                break;
            }
            fail_stream_from_pump(s, &dqerr);
            break;
        }

        if (!validate_dequeued_vbuf(s, &vbuf)) {
            if (vbuf.index < s->buffer_count) {
                camera_err_t qerr = {0};
                xSemaphoreTake(s->io_lock, portMAX_DELAY);
                bool qok = qbuf_index(s->fd, vbuf.index, &qerr);
                xSemaphoreGive(s->io_lock);
                if (!qok) {
                    fail_stream_from_pump(s, &qerr);
                    break;
                }
            }
            continue;
        }

        if (s->settled_count < s->cfg.settle) {
            s->settled_count++;
            camera_err_t qerr = {0};
            xSemaphoreTake(s->io_lock, portMAX_DELAY);
            bool qok = qbuf_index(s->fd, vbuf.index, &qerr);
            xSemaphoreGive(s->io_lock);
            if (!qok) {
                fail_stream_from_pump(s, &qerr);
                break;
            }
            continue;
        }

        int64_t ts_us = camera_v4l2_buffer_timestamp_us(&vbuf);
        int evict_idx = -1;

        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        if (s->pump_stop_req) {
            xSemaphoreGive(s->state_lock);
            break;
        }
        if (s->driver_count > 0) {
            s->driver_count--;
        }
        if (s->cfg.policy == CAMERA_POLICY_LATEST && s->ready_count > 0) {
            uint32_t old_idx = s->ready_ring[s->ready_head];
            s->ready_head = (s->ready_head + 1U) % CAMERA_MAX_BUFFERS;
            s->ready_count--;
            s->slots[old_idx].state = SLOT_RETURN_PENDING;
            s->stats.dropped++;
            evict_idx = (int)old_idx;
        }
        if (s->ready_count < CAMERA_MAX_BUFFERS) {
            camera_slot_t *slot = &s->slots[vbuf.index];
            slot->state = SLOT_READY;
            slot->vbuf = vbuf;
            slot->ptr = s->buffers[vbuf.index];
            slot->bytes = vbuf.bytesused;
            slot->timestamp_us = ts_us;
            s->ready_ring[s->ready_tail] = vbuf.index;
            s->ready_tail = (s->ready_tail + 1U) % CAMERA_MAX_BUFFERS;
            s->ready_count++;
            s->stats.captured++;
            wake_waiters_locked(s);
        } else {
            /* Defensive fallback: requeue if ready_ring somehow reached capacity. */
            s->slots[vbuf.index].state = SLOT_RETURN_PENDING;
            evict_idx = (int)vbuf.index;
        }
        xSemaphoreGive(s->state_lock);

        if (evict_idx >= 0) {
            camera_err_t qerr = {0};
            xSemaphoreTake(s->io_lock, portMAX_DELAY);
            bool qok = qbuf_index(s->fd, (uint32_t)evict_idx, &qerr);
            if (qok) {
                xSemaphoreTake(s->state_lock, portMAX_DELAY);
                if (s->slots[evict_idx].state == SLOT_RETURN_PENDING) {
                    s->slots[evict_idx].state = SLOT_DRIVER;
                    s->driver_count++;
                }
                xSemaphoreGive(s->state_lock);
            }
            xSemaphoreGive(s->io_lock);
            if (!qok) {
                fail_stream_from_pump(s, &qerr);
                break;
            }
        }
    }

    camera_err_t off_err = {0};
    xSemaphoreTake(s->io_lock, portMAX_DELAY);
    (void)camera_v4l2_streamoff(s->fd, &off_err);

    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    s->ready_head = 0;
    s->ready_tail = 0;
    s->ready_count = 0;
    s->driver_count = 0;
    for (uint32_t i = 0; i < s->buffer_count; ++i) {
        if (s->slots[i].state != SLOT_BORROWED) {
            s->slots[i].state = SLOT_FREE;
        }
    }
    s->pump_running = false;
    s->pump_stop_req = false;
    if (s->state == CAMERA_STATE_STREAMING) {
        s->state = CAMERA_STATE_CONFIGURED;
    }
    xSemaphoreGive(s->state_lock);
    xSemaphoreGive(s->io_lock);

    SemaphoreHandle_t done = s->pump_done_sem;
    xSemaphoreGive(done);
    camera_stream_unref(s);
    vTaskDelete(NULL);
}

static const camera_ctrl_desc_t *find_stream_ctrl(const camera_stream_t *s, const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < s->control_count; ++i) {
        if (strcmp(s->controls[i].name, name) == 0) {
            return &s->controls[i];
        }
    }
    return NULL;
}

static bool apply_initial_controls_locked(camera_stream_t *s, const camera_ctrl_init_t *ctrls,
                                          size_t count, camera_err_t *err)
{
    for (size_t i = 0; i < count; ++i) {
        const camera_ctrl_desc_t *desc = find_stream_ctrl(s, ctrls[i].name);
        if (desc == NULL) {
            camera_err_set(err, CAM_ERR_UNSUPPORTED, "control '%s' is not supported by this camera", ctrls[i].name);
            return false;
        }
        int64_t val = ctrls[i].value;
        if (ctrls[i].is_bool && !desc->is_bool && (desc->min != 0 || desc->max != 1)) {
            camera_err_set(err, CAM_ERR_UNSUPPORTED, "control '%s' expects an integer", ctrls[i].name);
            return false;
        }
        if (!camera_v4l2_set_control(s->fd, desc, val, err)) {
            return false;
        }
    }
    return true;
}

static bool start_internal(camera_stream_t *s, camera_err_t *err)
{
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    if (s->state == CAMERA_STATE_STREAMING) {
        xSemaphoreGive(s->state_lock);
        return true;
    }
    if (s->state != CAMERA_STATE_CONFIGURED) {
        camera_err_set(err, CAM_ERR_DRIVER, "cannot start stream in state '%s'", camera_state_str(s->state));
        xSemaphoreGive(s->state_lock);
        return false;
    }
    if (s->borrowed_count >= s->buffer_count) {
        camera_err_set(err, CAM_ERR_BUSY, "cannot start stream while all buffers are borrowed");
        xSemaphoreGive(s->state_lock);
        return false;
    }

    uint32_t queued = 0;
    uint32_t queue_idxs[CAMERA_MAX_BUFFERS];
    for (uint32_t i = 0; i < s->buffer_count; ++i) {
        if (s->slots[i].state == SLOT_FREE) {
            queue_idxs[queued++] = i;
        }
    }
    xSemaphoreGive(s->state_lock);

    xSemaphoreTake(s->io_lock, portMAX_DELAY);
    for (uint32_t k = 0; k < queued; ++k) {
        if (!qbuf_index(s->fd, queue_idxs[k], err)) {
            xSemaphoreGive(s->io_lock);
            return false;
        }
        /* Keep SLOT_DRIVER accurate per QBUF because esp_video retains queued elements on !started. */
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        s->slots[queue_idxs[k]].state = SLOT_DRIVER;
        s->driver_count++;
        xSemaphoreGive(s->state_lock);
    }
    xSemaphoreGive(s->io_lock);

    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    uint32_t drv_total = s->driver_count;
    xSemaphoreGive(s->state_lock);
    if (drv_total == 0) {
        camera_err_set(err, CAM_ERR_DRIVER, "no driver buffers queued");
        return false;
    }

    xSemaphoreTake(s->pump_start_sem, 0);
    xSemaphoreTake(s->pump_done_sem, 0);
    while (xSemaphoreTake(s->pump_sem, 0) == pdTRUE) {
    }

    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    s->pump_stop_req = false;
    s->pump_start_ok = false;
    s->settled_count = 0;
    memset(&s->start_err, 0, sizeof(s->start_err));
    memset(&s->fault_err, 0, sizeof(s->fault_err));
    s->pump_running = true;
    s->pump_task_alive = true;
    s->state = CAMERA_STATE_STREAMING;
    xSemaphoreGive(s->state_lock);

    camera_stream_retain(s);

#if CONFIG_IDF_TARGET_ESP32P4 && !CONFIG_FREERTOS_UNICORE
    /* ESP32-P4 dw_gdma0 interrupt affinity requires STREAMON and capture on Core 0. */
    BaseType_t core = 0;
#else
    BaseType_t core = tskNO_AFFINITY;
#endif
    BaseType_t created = xTaskCreatePinnedToCore(camera_pump_task, "cam_pump", CAMERA_PUMP_STACK_SIZE,
                                                 s, uxTaskPriorityGet(NULL) + 1, NULL, core);
    if (created != pdPASS) {
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        s->pump_running = false;
        s->pump_task_alive = false;
        s->state = CAMERA_STATE_CONFIGURED;
        xSemaphoreGive(s->state_lock);
        camera_stream_unref(s);
        camera_err_set(err, CAM_ERR_NO_MEM, "failed to create camera pump task");
        return false;
    }

    xSemaphoreTake(s->pump_start_sem, portMAX_DELAY);
    if (!s->pump_start_ok) {
        xSemaphoreTake(s->pump_done_sem, portMAX_DELAY);
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        s->pump_task_alive = false;
        s->state = CAMERA_STATE_CONFIGURED;
        xSemaphoreGive(s->state_lock);
        if (err != NULL) {
            *err = s->start_err;
        }
        return false;
    }
    return true;
}

static void stop_pump_if_alive(camera_stream_t *s)
{
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    bool alive = s->pump_task_alive;
    if (alive) {
        s->pump_stop_req = true;
    }
    xSemaphoreGive(s->state_lock);

    if (alive) {
        xSemaphoreGive(s->pump_sem);
        xSemaphoreTake(s->pump_done_sem, portMAX_DELAY);
        xSemaphoreTake(s->state_lock, portMAX_DELAY);
        s->pump_task_alive = false;
        xSemaphoreGive(s->state_lock);
    }
}

static bool configure_fd_and_buffers(camera_stream_t *s, const camera_open_cfg_t *cfg, camera_err_t *err)
{
    uint32_t chosen_fmt = 0;
    uint32_t target_w = 0;
    uint32_t target_h = 0;

    if (!camera_negotiate_format_size(s->fd, cfg->width, cfg->height,
                                      cfg->preferred_format_count > 0 ? cfg->preferred_formats : NULL,
                                      cfg->preferred_format_count, cfg->nearest,
                                      &chosen_fmt, &target_w, &target_h, err)) {
        return false;
    }

    uint32_t actual_fmt = 0;
    uint32_t actual_w = 0;
    uint32_t actual_h = 0;
    uint32_t sizeimage = 0;
    if (!camera_v4l2_set_format(s->fd, chosen_fmt, target_w, target_h,
                                &actual_fmt, &actual_w, &actual_h, &sizeimage, err)) {
        return false;
    }

    if (cfg->fps > 0 && !camera_v4l2_set_fps(s->fd, cfg->fps, err)) {
        return false;
    }

    uint32_t req_bufs = cfg->buffers > 0 ? cfg->buffers : CAMERA_DEFAULT_BUFFERS;
    if (req_bufs > CAMERA_MAX_BUFFERS) {
        req_bufs = CAMERA_MAX_BUFFERS;
    }

    uint32_t actual_bufs = 0;
    if (!camera_v4l2_alloc_buffers(s->fd, req_bufs, s->buffers, s->buffer_lengths, &actual_bufs, err)) {
        return false;
    }

    camera_v4l2_query_controls(s->fd, s->controls, CAMERA_MAX_CONTROLS, &s->control_count);
    if (cfg->control_count > 0 && !apply_initial_controls_locked(s, cfg->controls, cfg->control_count, err)) {
        camera_v4l2_free_buffers(s->fd, s->buffers, s->buffer_lengths, actual_bufs);
        return false;
    }

    s->cfg = *cfg;
    s->cfg.buffers = actual_bufs;
    s->width = actual_w;
    s->height = actual_h;
    s->pixel_format = actual_fmt;
    s->fps = camera_v4l2_get_fps(s->fd);
    s->buffer_count = actual_bufs;
    memset(s->slots, 0, sizeof(s->slots));
    s->ready_head = 0;
    s->ready_tail = 0;
    s->ready_count = 0;
    s->driver_count = 0;

    char fcc[5];
    camera_fourcc_to_str(s->pixel_format, fcc);
    ESP_LOGI(TAG, "Configured %s: %ux%u %s fps=%u buffers=%u sizeimage=%u policy=%s settle=%u",
             s->path, (unsigned)s->width, (unsigned)s->height, fcc, (unsigned)s->fps,
             (unsigned)s->buffer_count, (unsigned)sizeimage,
             camera_policy_str(s->cfg.policy), (unsigned)s->cfg.settle);
    return true;
}

static void destroy_stream(camera_stream_t *s)
{
    if (s == NULL) {
        return;
    }
    camera_v4l2_free_buffers(s->fd, s->buffers, s->buffer_lengths, s->buffer_count);
    camera_v4l2_close_fd(s->fd);
    s->fd = -1;
    if (s->path_reserved) {
        camera_path_release(s->path);
        s->path_reserved = false;
    }

    /* Always release the hardware lease unconditionally on teardown even if driver close failed. */
    esp_err_t rel_err = claw_lua_hw_release(&s->hw_lease);
    if (rel_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to release hw lease for %s: %s", s->path, esp_err_to_name(rel_err));
    }

    if (s->state_lock != NULL) {
        vSemaphoreDelete(s->state_lock);
    }
    if (s->ctrl_lock != NULL) {
        vSemaphoreDelete(s->ctrl_lock);
    }
    if (s->io_lock != NULL) {
        vSemaphoreDelete(s->io_lock);
    }
    if (s->pump_sem != NULL) {
        vSemaphoreDelete(s->pump_sem);
    }
    if (s->pump_start_sem != NULL) {
        vSemaphoreDelete(s->pump_start_sem);
    }
    if (s->pump_done_sem != NULL) {
        vSemaphoreDelete(s->pump_done_sem);
    }
    free(s);
}

bool camera_stream_open(lua_State *L, const char *dev_path, bool removable, const camera_open_cfg_t *cfg,
                        camera_stream_t **out_stream, camera_err_t *err)
{
    *out_stream = NULL;
    if (dev_path == NULL || dev_path[0] == '\0' || strlen(dev_path) >= CAMERA_DEV_PATH_MAX) {
        camera_err_set(err, CAM_ERR_NOT_FOUND, "invalid camera device path");
        return false;
    }

    camera_stream_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        camera_err_set(err, CAM_ERR_NO_MEM, "out of memory allocating camera stream");
        return false;
    }

    atomic_init(&s->refs, 1);
    s->fd = -1;
    strlcpy(s->path, dev_path, sizeof(s->path));
    s->state = CAMERA_STATE_CONFIGURED;
    s->state_lock = xSemaphoreCreateMutexStatic(&s->state_lock_buf);
    s->ctrl_lock = xSemaphoreCreateMutexStatic(&s->ctrl_lock_buf);
    s->io_lock = xSemaphoreCreateMutexStatic(&s->io_lock_buf);
    s->pump_sem = xSemaphoreCreateBinaryStatic(&s->pump_sem_buf);
    s->pump_start_sem = xSemaphoreCreateBinaryStatic(&s->pump_start_sem_buf);
    s->pump_done_sem = xSemaphoreCreateBinaryStatic(&s->pump_done_sem_buf);

    if (!camera_path_acquire(s->path, err)) {
        destroy_stream(s);
        return false;
    }
    s->path_reserved = true;

    if (!removable) {
        char key[CLAW_HW_KEY_SIZE];
        const char *keys[] = { claw_hw_key_device(key, sizeof(key), "camera") };
        esp_err_t claim_err = claw_lua_hw_claim(L, &s->hw_lease, "lua/camera", keys, 1);
        if (claim_err == CLAW_HW_ERR_CONFLICT) {
            camera_err_set(err, CAM_ERR_BUSY, "onboard camera hardware is claimed by another task");
            destroy_stream(s);
            return false;
        }
        /* ESP_ERR_NOT_FOUND means the board catalog has no explicit device:camera entry; per-path lock still applies. */
        if (claim_err != ESP_OK && claim_err != ESP_ERR_NOT_FOUND) {
            camera_err_set(err, CAM_ERR_BUSY, "camera claim failed (%s)", esp_err_to_name(claim_err));
            destroy_stream(s);
            return false;
        }
    }

    s->fd = camera_v4l2_open_fd(s->path, err);
    if (s->fd < 0) {
        destroy_stream(s);
        return false;
    }

    if (!configure_fd_and_buffers(s, cfg, err)) {
        destroy_stream(s);
        return false;
    }

    if (cfg->start && !start_internal(s, err)) {
        destroy_stream(s);
        return false;
    }

    *out_stream = s;
    return true;
}

bool camera_stream_start(camera_stream_t *stream, camera_err_t *err)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    bool ok = start_internal(stream, err);
    xSemaphoreGive(stream->ctrl_lock);
    return ok;
}

bool camera_stream_stop(camera_stream_t *stream, camera_err_t *err)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    camera_state_t st = stream->state;
    xSemaphoreGive(stream->state_lock);

    if (st == CAMERA_STATE_CONFIGURED) {
        xSemaphoreGive(stream->ctrl_lock);
        return true;
    }
    if (st != CAMERA_STATE_STREAMING && st != CAMERA_STATE_FAULTED) {
        camera_err_set(err, CAM_ERR_DRIVER, "cannot stop stream in state '%s'", camera_state_str(st));
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }

    stop_pump_if_alive(stream);

    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    if (stream->state == CAMERA_STATE_FAULTED) {
        stream->state = CAMERA_STATE_CONFIGURED;
    }
    xSemaphoreGive(stream->state_lock);
    xSemaphoreGive(stream->ctrl_lock);
    return true;
}

bool camera_stream_reconfigure(camera_stream_t *stream, const camera_open_cfg_t *cfg, camera_err_t *err)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    camera_state_t st = stream->state;
    uint32_t borrowed = stream->borrowed_count;
    xSemaphoreGive(stream->state_lock);

    if (st == CAMERA_STATE_DRAINING || st == CAMERA_STATE_CLOSED) {
        camera_err_set(err, CAM_ERR_DRIVER, "cannot reconfigure closed stream");
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }
    if (borrowed > 0) {
        camera_err_set(err, CAM_ERR_BUSY, "cannot reconfigure while %u frame(s) are borrowed", (unsigned)borrowed);
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }

    bool was_streaming = (st == CAMERA_STATE_STREAMING);
    bool same_fmt = (cfg->preferred_format_count == 0) ||
                    (cfg->preferred_format_count == 1 && cfg->preferred_formats[0] == stream->pixel_format);
    bool same_hw_cfg = (st != CAMERA_STATE_FAULTED) &&
                       (cfg->width == stream->width) && (cfg->height == stream->height) &&
                       (cfg->buffers == stream->buffer_count) && (cfg->fps == stream->cfg.fps) &&
                       (cfg->control_count == 0) && same_fmt;

    if (same_hw_cfg) {
        uint32_t evict_idxs[CAMERA_MAX_BUFFERS];
        uint32_t evict_n = 0;
        bool wake_pump = false;

        xSemaphoreTake(stream->io_lock, portMAX_DELAY);
        xSemaphoreTake(stream->state_lock, portMAX_DELAY);
        if (cfg->settle != stream->cfg.settle) {
            stream->settled_count = 0;
        }
        stream->cfg.policy = cfg->policy;
        stream->cfg.settle = cfg->settle;
        stream->cfg.nearest = cfg->nearest;
        if (cfg->policy == CAMERA_POLICY_LATEST && stream->ready_count > 1) {
            while (stream->ready_count > 1) {
                uint32_t old_idx = stream->ready_ring[stream->ready_head];
                stream->ready_head = (stream->ready_head + 1U) % CAMERA_MAX_BUFFERS;
                stream->ready_count--;
                stream->slots[old_idx].state = SLOT_RETURN_PENDING;
                stream->stats.dropped++;
                evict_idxs[evict_n++] = old_idx;
            }
        }
        xSemaphoreGive(stream->state_lock);

        for (uint32_t k = 0; k < evict_n; ++k) {
            uint32_t idx = evict_idxs[k];
            camera_err_t qerr = {0};
            if (was_streaming && !stream->pump_stop_req) {
                if (!qbuf_index(stream->fd, idx, &qerr)) {
                    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
                    stream->slots[idx].state = SLOT_FREE;
                    stream->stats.errors++;
                    stream->fault_err = qerr;
                    stream->state = CAMERA_STATE_FAULTED;
                    stream->pump_stop_req = true;
                    wake_waiters_locked(stream);
                    xSemaphoreGive(stream->state_lock);
                    xSemaphoreGive(stream->io_lock);
                    xSemaphoreGive(stream->pump_sem);
                    if (err != NULL) {
                        *err = qerr;
                    }
                    xSemaphoreGive(stream->ctrl_lock);
                    return false;
                }
                xSemaphoreTake(stream->state_lock, portMAX_DELAY);
                if (stream->driver_count == 0) {
                    wake_pump = true;
                }
                stream->slots[idx].state = SLOT_DRIVER;
                stream->driver_count++;
                xSemaphoreGive(stream->state_lock);
            } else {
                xSemaphoreTake(stream->state_lock, portMAX_DELAY);
                stream->slots[idx].state = SLOT_FREE;
                xSemaphoreGive(stream->state_lock);
            }
        }
        xSemaphoreGive(stream->io_lock);
        if (wake_pump) {
            xSemaphoreGive(stream->pump_sem);
        }
        xSemaphoreGive(stream->ctrl_lock);
        return true;
    }

    if (was_streaming || st == CAMERA_STATE_FAULTED) {
        stop_pump_if_alive(stream);
    }

    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    borrowed = stream->borrowed_count;
    xSemaphoreGive(stream->state_lock);
    if (borrowed > 0) {
        camera_err_set(err, CAM_ERR_BUSY, "cannot reconfigure while %u frame(s) are borrowed", (unsigned)borrowed);
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }

    xSemaphoreTake(stream->io_lock, portMAX_DELAY);
    camera_v4l2_free_buffers(stream->fd, stream->buffers, stream->buffer_lengths, stream->buffer_count);
    stream->buffer_count = 0;
    xSemaphoreGive(stream->io_lock);

    if (!configure_fd_and_buffers(stream, cfg, err)) {
        xSemaphoreTake(stream->state_lock, portMAX_DELAY);
        stream->state = CAMERA_STATE_FAULTED;
        stream->fault_err = *err;
        xSemaphoreGive(stream->state_lock);
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }

    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    stream->state = CAMERA_STATE_CONFIGURED;
    xSemaphoreGive(stream->state_lock);

    bool ok = true;
    if (was_streaming) {
        ok = start_internal(stream, err);
    }
    xSemaphoreGive(stream->ctrl_lock);
    return ok;
}

void camera_stream_init_reconf_cfg(camera_stream_t *stream, camera_open_cfg_t *out_cfg)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->width = stream->width;
    out_cfg->height = stream->height;
    out_cfg->preferred_formats[0] = stream->pixel_format;
    out_cfg->preferred_format_count = stream->pixel_format != 0 ? 1 : 0;
    out_cfg->nearest = stream->cfg.nearest;
    out_cfg->fps = stream->cfg.fps;
    out_cfg->buffers = stream->buffer_count;
    out_cfg->policy = stream->cfg.policy;
    out_cfg->settle = stream->cfg.settle;
    out_cfg->start = false;
    xSemaphoreGive(stream->ctrl_lock);
}

bool camera_stream_try_acquire_frame(camera_stream_t *stream, camera_frame_t *out_frame, camera_err_t *err)
{
    if (err != NULL) {
        memset(err, 0, sizeof(*err));
    }
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    if (stream->state == CAMERA_STATE_FAULTED) {
        if (err != NULL) {
            *err = stream->fault_err;
        }
        xSemaphoreGive(stream->state_lock);
        return false;
    }
    if (stream->state != CAMERA_STATE_STREAMING) {
        camera_err_set(err, CAM_ERR_DRIVER, "stream is %s", camera_state_str(stream->state));
        xSemaphoreGive(stream->state_lock);
        return false;
    }
    if (stream->ready_count == 0) {
        xSemaphoreGive(stream->state_lock);
        return false;
    }

    uint32_t idx = stream->ready_ring[stream->ready_head];
    stream->ready_head = (stream->ready_head + 1U) % CAMERA_MAX_BUFFERS;
    stream->ready_count--;

    camera_slot_t *slot = &stream->slots[idx];
    slot->state = SLOT_BORROWED;
    stream->borrowed_count++;
    camera_stream_retain(stream);

    out_frame->data = slot->ptr;
    out_frame->bytes = slot->bytes;
    out_frame->width = stream->width;
    out_frame->height = stream->height;
    out_frame->pixel_format = stream->pixel_format;
    camera_fourcc_to_str(stream->pixel_format, out_frame->format);
    out_frame->timestamp_us = slot->timestamp_us;
    out_frame->stream = stream;
    xSemaphoreGive(stream->state_lock);
    return true;
}

void camera_stream_release_frame(camera_stream_t *stream, const uint8_t *data)
{
    if (stream == NULL) {
        return;
    }
    bool wake_pump = false;
    if (data != NULL) {
        xSemaphoreTake(stream->io_lock, portMAX_DELAY);
        xSemaphoreTake(stream->state_lock, portMAX_DELAY);
        int found_idx = -1;
        bool requeue_now = false;
        for (uint32_t i = 0; i < stream->buffer_count; ++i) {
            if (stream->slots[i].state == SLOT_BORROWED && stream->slots[i].ptr == data) {
                found_idx = (int)i;
                if (stream->borrowed_count > 0) {
                    stream->borrowed_count--;
                }
                if (stream->state == CAMERA_STATE_STREAMING && stream->pump_running && !stream->pump_stop_req) {
                    stream->slots[i].state = SLOT_RETURN_PENDING;
                    requeue_now = true;
                } else {
                    stream->slots[i].state = SLOT_FREE;
                }
                break;
            }
        }
        xSemaphoreGive(stream->state_lock);

        if (found_idx >= 0 && requeue_now) {
            camera_err_t qerr = {0};
            if (qbuf_index(stream->fd, (uint32_t)found_idx, &qerr)) {
                xSemaphoreTake(stream->state_lock, portMAX_DELAY);
                if (stream->slots[found_idx].state == SLOT_RETURN_PENDING) {
                    if (stream->driver_count == 0) {
                        wake_pump = true;
                    }
                    stream->slots[found_idx].state = SLOT_DRIVER;
                    stream->driver_count++;
                }
                xSemaphoreGive(stream->state_lock);
            } else {
                xSemaphoreTake(stream->state_lock, portMAX_DELAY);
                if (stream->slots[found_idx].state == SLOT_RETURN_PENDING) {
                    stream->slots[found_idx].state = SLOT_FREE;
                }
                stream->stats.errors++;
                if (stream->state == CAMERA_STATE_STREAMING && !stream->pump_stop_req) {
                    stream->fault_err = qerr;
                    stream->state = CAMERA_STATE_FAULTED;
                    stream->pump_stop_req = true;
                    wake_waiters_locked(stream);
                    wake_pump = true;
                }
                xSemaphoreGive(stream->state_lock);
            }
        }
        xSemaphoreGive(stream->io_lock);
    }
    if (wake_pump) {
        xSemaphoreGive(stream->pump_sem);
    }
    camera_stream_unref(stream);
}

void camera_stream_detach(camera_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    stop_pump_if_alive(stream);

    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    stream->state = stream->borrowed_count > 0 ? CAMERA_STATE_DRAINING : CAMERA_STATE_CLOSED;
    wake_waiters_locked(stream);
    xSemaphoreGive(stream->state_lock);
    xSemaphoreGive(stream->ctrl_lock);
}

void camera_stream_retain(camera_stream_t *stream)
{
    if (stream != NULL) {
        atomic_fetch_add(&stream->refs, 1);
    }
}

void camera_stream_unref(camera_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    if (atomic_fetch_sub(&stream->refs, 1) == 1) {
        destroy_stream(stream);
    }
}

bool camera_stream_get_control(camera_stream_t *stream, const char *name, bool *out_is_bool,
                               int64_t *out_value, camera_err_t *err)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    const camera_ctrl_desc_t *desc = find_stream_ctrl(stream, name);
    if (desc == NULL) {
        camera_err_set(err, CAM_ERR_UNSUPPORTED, "control '%s' is not supported", name ? name : "");
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }
    *out_is_bool = desc->is_bool;
    bool ok = camera_v4l2_get_control(stream->fd, desc, out_value, err);
    xSemaphoreGive(stream->ctrl_lock);
    return ok;
}

bool camera_stream_set_control(camera_stream_t *stream, const char *name, bool has_bool,
                               bool bool_val, int64_t int_val, camera_err_t *err)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    const camera_ctrl_desc_t *desc = find_stream_ctrl(stream, name);
    if (desc == NULL) {
        camera_err_set(err, CAM_ERR_UNSUPPORTED, "control '%s' is not supported", name ? name : "");
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }
    if (desc->is_bool != has_bool) {
        camera_err_set(err, CAM_ERR_UNSUPPORTED,
                       desc->is_bool ? "control '%s' expects a boolean" : "control '%s' expects an integer",
                       name);
        xSemaphoreGive(stream->ctrl_lock);
        return false;
    }
    int64_t val = has_bool ? (bool_val ? 1 : 0) : int_val;
    bool ok = camera_v4l2_set_control(stream->fd, desc, val, err);
    xSemaphoreGive(stream->ctrl_lock);
    return ok;
}

void camera_stream_get_controls(camera_stream_t *stream, camera_ctrl_desc_t *out, uint32_t max_count, uint32_t *out_count)
{
    xSemaphoreTake(stream->ctrl_lock, portMAX_DELAY);
    uint32_t n = stream->control_count < max_count ? stream->control_count : max_count;
    if (n > 0 && out != NULL) {
        memcpy(out, stream->controls, n * sizeof(camera_ctrl_desc_t));
    }
    *out_count = n;
    xSemaphoreGive(stream->ctrl_lock);
}

void camera_stream_get_info(camera_stream_t *stream, camera_stream_info_t *out)
{
    memset(out, 0, sizeof(*out));
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    strlcpy(out->path, stream->path, sizeof(out->path));
    out->width = stream->width;
    out->height = stream->height;
    out->pixel_format = stream->pixel_format;
    camera_fourcc_to_str(stream->pixel_format, out->format);
    out->fps = stream->fps;
    out->buffers = stream->buffer_count;
    out->policy = stream->cfg.policy;
    out->state = stream->state;
    out->borrowed_frames = stream->borrowed_count;
    xSemaphoreGive(stream->state_lock);
}

void camera_stream_get_stats(camera_stream_t *stream, camera_stream_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    *out = stream->stats;
    xSemaphoreGive(stream->state_lock);
}

void camera_stream_record_timeout(camera_stream_t *stream)
{
    xSemaphoreTake(stream->state_lock, portMAX_DELAY);
    stream->stats.timeouts++;
    xSemaphoreGive(stream->state_lock);
}

static bool stream_wait_ready(void *ctx)
{
    camera_stream_t *s = (camera_stream_t *)ctx;
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    bool ready = (s->ready_count > 0) || (s->state == CAMERA_STATE_FAULTED) ||
                 (s->state == CAMERA_STATE_DRAINING) || (s->state == CAMERA_STATE_CLOSED);
    xSemaphoreGive(s->state_lock);
    return ready;
}

static void stream_wait_bind(void *ctx, claw_lua_wait_node_t *node)
{
    camera_stream_t *s = (camera_stream_t *)ctx;
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    node->next = s->waiters;
    s->waiters = node;
    xSemaphoreGive(s->state_lock);
}

static void stream_wait_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    camera_stream_t *s = (camera_stream_t *)ctx;
    xSemaphoreTake(s->state_lock, portMAX_DELAY);
    claw_lua_wait_node_t **pp = &s->waiters;
    while (*pp != NULL) {
        if (*pp == node) {
            *pp = node->next;
            node->next = NULL;
            break;
        }
        pp = &(*pp)->next;
    }
    xSemaphoreGive(s->state_lock);
}

static const claw_lua_wait_ops_t s_stream_wait_ops = {
    .ready = stream_wait_ready,
    .bind = stream_wait_bind,
    .unbind = stream_wait_unbind,
    .next_deadline_us = NULL,
};

void camera_stream_wait_source(camera_stream_t *stream, claw_lua_wait_source_t *out)
{
    out->ops = &s_stream_wait_ops;
    out->ctx = stream;
}
