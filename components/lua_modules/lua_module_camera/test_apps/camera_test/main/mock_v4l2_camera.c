/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "camera_linux_v4l2.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_image.h"
#include "linux/v4l2-controls.h"
#include "linux/videodev2.h"
#include "mock_v4l2_camera.h"

#define MOCK_MAX_DEVICES 2
#define MOCK_MAX_BUFS    8
#define MOCK_MAX_CTRLS   4

typedef struct {
    uint32_t cid;
    uint32_t type;
    char name[32];
    int64_t min;
    int64_t max;
    uint64_t step;
    int64_t def;
    int64_t val;
    bool write_only;
} mock_ctrl_t;

typedef struct {
    uint8_t *buf;
    size_t len;
    bool mapped;
    bool queued;
} mock_buf_slot_t;

typedef struct {
    const char *path;
    esp_video_device_source_t source;
    bool removable;

    bool opened;
    bool streaming;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t fps;
    uint32_t dqbuf_timeout_ms;

    mock_buf_slot_t slots[MOCK_MAX_BUFS];
    uint32_t buf_count;
    uint32_t mapped_count;
    uint32_t q_ring[MOCK_MAX_BUFS];
    uint32_t q_head;
    uint32_t q_tail;
    uint32_t q_count;

    uint32_t done_ring[MOCK_MAX_BUFS];
    uint32_t done_head;
    uint32_t done_tail;
    uint32_t done_count;
    struct {
        uint32_t flags;
        uint32_t bytesused;
        uint32_t sequence;
        int64_t timestamp_us;
    } slot_meta[MOCK_MAX_BUFS];

    SemaphoreHandle_t q_sem;
    StaticSemaphore_t q_sem_buf;
    SemaphoreHandle_t done_sem;
    StaticSemaphore_t done_sem_buf;
    SemaphoreHandle_t sensor_done_sem;
    StaticSemaphore_t sensor_done_sem_buf;

    mock_ctrl_t ctrls[MOCK_MAX_CTRLS];
    uint32_t ctrl_count;

    uint32_t frame_interval_ms;
    bool sensor_mode;
    bool sensor_running;
    bool sensor_stop;
    uint32_t sensor_period_ms;
    uint32_t backup_drops;
    uint32_t alloc_count;

    uint32_t seq;
    uint32_t frames_delivered;
    bool inject_oom;
    bool inject_streamon_oom;
    bool inject_mmap_null;
    int32_t disconnect_after;
    uint32_t corrupt_next;
} mock_dev_t;

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static mock_dev_t s_devs[MOCK_MAX_DEVICES];
static bool s_initialized;

static void init_dev0(mock_dev_t *d)
{
    memset(d, 0, sizeof(*d));
    d->path = "/dev/video2";
    d->source = ESP_VIDEO_DEVICE_SOURCE_DVP;
    d->removable = false;
    d->width = 640;
    d->height = 480;
    d->pixel_format = V4L2_PIX_FMT_UYVY;
    d->fps = 15;
    d->dqbuf_timeout_ms = 500;
    d->frame_interval_ms = 2;
    d->disconnect_after = -1;
    d->q_sem = xSemaphoreCreateBinaryStatic(&d->q_sem_buf);
    d->done_sem = xSemaphoreCreateBinaryStatic(&d->done_sem_buf);
    d->sensor_done_sem = xSemaphoreCreateBinaryStatic(&d->sensor_done_sem_buf);

    d->ctrl_count = 3;
    d->ctrls[0] = (mock_ctrl_t) {
        .cid = V4L2_CID_HFLIP, .type = V4L2_CTRL_TYPE_BOOLEAN,
        .name = "hmirror", .min = 0, .max = 1, .step = 1, .def = 0, .val = 0,
    };
    d->ctrls[1] = (mock_ctrl_t) {
        .cid = V4L2_CID_VFLIP, .type = V4L2_CTRL_TYPE_BOOLEAN,
        .name = "vflip", .min = 0, .max = 1, .step = 1, .def = 0, .val = 0,
        .write_only = true,
    };
    d->ctrls[2] = (mock_ctrl_t) {
        .cid = V4L2_CID_BRIGHTNESS, .type = V4L2_CTRL_TYPE_INTEGER,
        .name = "brightness", .min = -10, .max = 10, .step = 1, .def = 0, .val = 0,
    };
}

static void init_dev1(mock_dev_t *d)
{
    memset(d, 0, sizeof(*d));
    d->path = "/dev/video40";
    d->source = ESP_VIDEO_DEVICE_SOURCE_USB_UVC;
    d->removable = true;
    d->width = 320;
    d->height = 240;
    d->pixel_format = V4L2_PIX_FMT_YUYV;
    d->fps = 30;
    d->dqbuf_timeout_ms = 500;
    d->frame_interval_ms = 2;
    d->disconnect_after = -1;
    d->q_sem = xSemaphoreCreateBinaryStatic(&d->q_sem_buf);
    d->done_sem = xSemaphoreCreateBinaryStatic(&d->done_sem_buf);
    d->sensor_done_sem = xSemaphoreCreateBinaryStatic(&d->sensor_done_sem_buf);

    d->ctrl_count = 1;
    d->ctrls[0] = (mock_ctrl_t) {
        .cid = V4L2_CID_GAIN, .type = V4L2_CTRL_TYPE_INTEGER,
        .name = "gain", .min = 0, .max = 100, .step = 5, .def = 20, .val = 20,
    };
}

static void free_dev_slots(mock_dev_t *d)
{
    for (uint32_t i = 0; i < MOCK_MAX_BUFS; ++i) {
        if (d->slots[i].buf != NULL) {
            free(d->slots[i].buf);
            d->slots[i].buf = NULL;
        }
        d->slots[i].len = 0;
        d->slots[i].mapped = false;
        d->slots[i].queued = false;
    }
    d->buf_count = 0;
    d->mapped_count = 0;
    d->q_head = 0;
    d->q_tail = 0;
    d->q_count = 0;
}

static void stop_sensor_task(mock_dev_t *d)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool running = d->sensor_running;
    if (running) {
        d->sensor_stop = true;
    }
    xSemaphoreGive(s_lock);
    if (running) {
        xSemaphoreTake(d->sensor_done_sem, portMAX_DELAY);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        d->sensor_running = false;
        d->sensor_stop = false;
        xSemaphoreGive(s_lock);
    }
}

static size_t frame_payload_bytes(const mock_dev_t *d)
{
    if (d->pixel_format == V4L2_PIX_FMT_JPEG) {
        return 102400U;
    }
    return (size_t)d->width * (size_t)d->height * 2U;
}

static void fill_slot_frame(mock_dev_t *d, uint32_t idx, uint32_t *out_flags,
                            uint32_t *out_bytes, uint32_t *out_seq, int64_t *out_ts)
{
    if (d->corrupt_next > 0) {
        uint32_t rem = d->corrupt_next--;
        if (rem % 2U == 0) {
            *out_flags = V4L2_BUF_FLAG_DONE | V4L2_BUF_FLAG_ERROR;
            *out_bytes = (uint32_t)d->slots[idx].len;
        } else {
            *out_flags = V4L2_BUF_FLAG_DONE;
            *out_bytes = 0;
        }
        *out_seq = d->seq;
        *out_ts = esp_timer_get_time();
        return;
    }

    uint32_t seq = ++d->seq;
    d->frames_delivered++;
    if (d->slots[idx].buf != NULL && d->slots[idx].len >= 4U) {
        d->slots[idx].buf[0] = (uint8_t)(seq & 0xffU);
        d->slots[idx].buf[1] = (uint8_t)((seq >> 8) & 0xffU);
        d->slots[idx].buf[2] = (uint8_t)((seq >> 16) & 0xffU);
        d->slots[idx].buf[3] = (uint8_t)((seq >> 24) & 0xffU);
    }
    uint32_t used = (uint32_t)d->slots[idx].len;
    if (d->pixel_format == V4L2_PIX_FMT_JPEG) {
        uint32_t var = 12000U + (seq % 1024U);
        if (var < used) {
            used = var;
        }
    }
    *out_flags = V4L2_BUF_FLAG_DONE;
    *out_bytes = used;
    *out_seq = seq;
    *out_ts = esp_timer_get_time();
}

static void sensor_task(void *arg)
{
    mock_dev_t *d = (mock_dev_t *)arg;
    while (true) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool stop = d->sensor_stop || !d->sensor_mode;
        uint32_t period = d->sensor_period_ms > 0 ? d->sensor_period_ms : 15U;
        if (!stop && d->streaming) {
            if (d->disconnect_after >= 0 && (int32_t)d->frames_delivered >= d->disconnect_after) {
                xSemaphoreGive(d->done_sem);
            } else if (d->q_count == 0) {
                d->backup_drops++;
            } else {
                uint32_t idx = d->q_ring[d->q_head];
                d->q_head = (d->q_head + 1U) % MOCK_MAX_BUFS;
                d->q_count--;
                d->slots[idx].queued = false;
                uint32_t fl = 0, bytesused = 0, sq = 0;
                int64_t ts = 0;
                fill_slot_frame(d, idx, &fl, &bytesused, &sq, &ts);
                d->slot_meta[idx].flags = fl;
                d->slot_meta[idx].bytesused = bytesused;
                d->slot_meta[idx].sequence = sq;
                d->slot_meta[idx].timestamp_us = ts;
                d->done_ring[d->done_tail] = idx;
                d->done_tail = (d->done_tail + 1U) % MOCK_MAX_BUFS;
                d->done_count++;
                xSemaphoreGive(d->done_sem);
            }
        }
        SemaphoreHandle_t done_sem = d->sensor_done_sem;
        xSemaphoreGive(s_lock);
        if (stop) {
            xSemaphoreGive(done_sem);
            vTaskDelete(NULL);
            return;
        }
        TickType_t ticks = pdMS_TO_TICKS(period);
        vTaskDelay(ticks > 0 ? ticks : 1);
    }
}

void mock_v4l2_reset(void)
{
    if (!s_initialized) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
        s_initialized = true;
    } else {
        for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
            stop_sensor_task(&s_devs[i]);
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
        free_dev_slots(&s_devs[i]);
    }
    init_dev0(&s_devs[0]);
    init_dev1(&s_devs[1]);
    xSemaphoreGive(s_lock);
}

static mock_dev_t *dev_by_fd(int fd)
{
    int idx = fd - 100;
    if (idx < 0 || idx >= MOCK_MAX_DEVICES || !s_devs[idx].opened) {
        return NULL;
    }
    return &s_devs[idx];
}

uint32_t mock_v4l2_active_fds(void)
{
    if (!s_initialized) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t n = 0;
    for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
        if (s_devs[i].opened) {
            n++;
        }
    }
    xSemaphoreGive(s_lock);
    return n;
}

uint32_t mock_v4l2_mapped_buffers(void)
{
    if (!s_initialized) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t n = 0;
    for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
        n += s_devs[i].mapped_count;
    }
    xSemaphoreGive(s_lock);
    return n;
}

esp_err_t esp_video_get_capture_device_count(size_t *count)
{
    if (count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *count = MOCK_MAX_DEVICES;
    return ESP_OK;
}

esp_err_t esp_video_get_capture_device_info(size_t index, esp_video_capture_device_info_t *info)
{
    if (index >= MOCK_MAX_DEVICES || info == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    memset(info, 0, sizeof(*info));
    strlcpy(info->path, s_devs[index].path, sizeof(info->path));
    info->source = s_devs[index].source;
    info->capabilities = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
    info->removable = s_devs[index].removable;
    return ESP_OK;
}

int camera_linux_open(const char *path, int flags)
{
    (void)flags;
    if (!s_initialized || path == NULL) {
        errno = ENOENT;
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
        if (strcmp(s_devs[i].path, path) == 0) {
            if (s_devs[i].opened) {
                xSemaphoreGive(s_lock);
                errno = EBUSY;
                return -1;
            }
            s_devs[i].opened = true;
            s_devs[i].streaming = false;
            xSemaphoreGive(s_lock);
            return 100 + i;
        }
    }
    xSemaphoreGive(s_lock);
    errno = ENOENT;
    return -1;
}

int camera_linux_close(int fd)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_fd(fd);
    if (d == NULL) {
        xSemaphoreGive(s_lock);
        errno = EBADF;
        return -1;
    }
    d->streaming = false;
    d->opened = false;
    free_dev_slots(d);
    xSemaphoreGive(s_lock);
    return 0;
}

static int handle_enum_fmt(mock_dev_t *d, struct v4l2_fmtdesc *desc)
{
    if (d == &s_devs[0]) {
        if (desc->index == 0) {
            desc->pixelformat = V4L2_PIX_FMT_UYVY;
            strlcpy((char *)desc->description, "YUV 4:2:2 (UYVY)", sizeof(desc->description));
            return 0;
        }
        if (desc->index == 1) {
            desc->pixelformat = V4L2_PIX_FMT_RGB565;
            strlcpy((char *)desc->description, "RGB565 LE", sizeof(desc->description));
            return 0;
        }
        if (desc->index == 2) {
            desc->pixelformat = V4L2_PIX_FMT_JPEG;
            desc->flags = V4L2_FMT_FLAG_COMPRESSED;
            strlcpy((char *)desc->description, "JPEG Compressed", sizeof(desc->description));
            return 0;
        }
    } else if (desc->index == 0) {
        desc->pixelformat = V4L2_PIX_FMT_YUYV;
        strlcpy((char *)desc->description, "YUV 4:2:2 (YUYV)", sizeof(desc->description));
        return 0;
    }
    errno = EINVAL;
    return -1;
}

static int handle_enum_framesizes(mock_dev_t *d, struct v4l2_frmsizeenum *fsz)
{
    if (d == &s_devs[0]) {
        if (fsz->pixel_format == V4L2_PIX_FMT_JPEG) {
            if (fsz->index == 0) {
                fsz->type = V4L2_FRMSIZE_TYPE_DISCRETE;
                fsz->discrete.width = 640;
                fsz->discrete.height = 480;
                return 0;
            }
            errno = EINVAL;
            return -1;
        }
        if (fsz->pixel_format != V4L2_PIX_FMT_UYVY && fsz->pixel_format != V4L2_PIX_FMT_RGB565) {
            errno = EINVAL;
            return -1;
        }
        if (fsz->index == 0) {
            fsz->type = V4L2_FRMSIZE_TYPE_DISCRETE;
            fsz->discrete.width = 640;
            fsz->discrete.height = 480;
            return 0;
        }
        if (fsz->index == 1) {
            fsz->type = V4L2_FRMSIZE_TYPE_DISCRETE;
            fsz->discrete.width = 1280;
            fsz->discrete.height = 720;
            return 0;
        }
        errno = EINVAL;
        return -1;
    }
    if (fsz->pixel_format != V4L2_PIX_FMT_YUYV || fsz->index != 0) {
        errno = EINVAL;
        return -1;
    }
    fsz->type = V4L2_FRMSIZE_TYPE_STEPWISE;
    fsz->stepwise.min_width = 160;
    fsz->stepwise.max_width = 640;
    fsz->stepwise.step_width = 16;
    fsz->stepwise.min_height = 120;
    fsz->stepwise.max_height = 480;
    fsz->stepwise.step_height = 8;
    return 0;
}

static int handle_enum_frameintervals(mock_dev_t *d, struct v4l2_frmivalenum *fival)
{
    if (d != &s_devs[0]) {
        errno = EINVAL;
        return -1;
    }
    if (fival->width == 640 && fival->height == 480) {
        if (fival->index == 0) {
            fival->type = V4L2_FRMIVAL_TYPE_DISCRETE;
            fival->discrete.numerator = 1;
            fival->discrete.denominator = 15;
            return 0;
        }
        if (fival->index == 1) {
            fival->type = V4L2_FRMIVAL_TYPE_DISCRETE;
            fival->discrete.numerator = 1;
            fival->discrete.denominator = 30;
            return 0;
        }
    } else if (fival->width == 1280 && fival->height == 720 && fival->index == 0) {
        fival->type = V4L2_FRMIVAL_TYPE_DISCRETE;
        fival->discrete.numerator = 1;
        fival->discrete.denominator = 25;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

static int handle_s_fmt(mock_dev_t *d, struct v4l2_format *fmt)
{
    uint32_t pf = fmt->fmt.pix.pixelformat;
    uint32_t w = fmt->fmt.pix.width;
    uint32_t h = fmt->fmt.pix.height;
    if (d == &s_devs[0]) {
        if (pf == V4L2_PIX_FMT_JPEG) {
            if (!(w == 640 && h == 480)) {
                errno = EINVAL;
                return -1;
            }
        } else if (pf == V4L2_PIX_FMT_UYVY || pf == V4L2_PIX_FMT_RGB565) {
            if (!((w == 640 && h == 480) || (w == 1280 && h == 720))) {
                errno = EINVAL;
                return -1;
            }
        } else {
            errno = EINVAL;
            return -1;
        }
        d->fps = (w == 1280) ? 25 : 15;
    } else {
        if (pf != V4L2_PIX_FMT_YUYV || w < 160 || w > 640 || h < 120 || h > 480 ||
                ((w - 160U) % 16U) != 0 || ((h - 120U) % 8U) != 0) {
            errno = EINVAL;
            return -1;
        }
        d->fps = 30;
    }
    d->pixel_format = pf;
    d->width = w;
    d->height = h;
    fmt->fmt.pix.width = w;
    fmt->fmt.pix.height = h;
    fmt->fmt.pix.pixelformat = pf;
    fmt->fmt.pix.sizeimage = (uint32_t)frame_payload_bytes(d);
    return 0;
}

static mock_ctrl_t *find_ctrl_by_cid(mock_dev_t *d, uint32_t cid)
{
    for (uint32_t i = 0; i < d->ctrl_count; ++i) {
        if (d->ctrls[i].cid == cid) {
            return &d->ctrls[i];
        }
    }
    return NULL;
}

static int handle_query_ext_ctrl(mock_dev_t *d, struct v4l2_query_ext_ctrl *q)
{
    const mock_ctrl_t *found = NULL;
    if (q->id & V4L2_CTRL_FLAG_NEXT_CTRL) {
        uint32_t cur = q->id & ~V4L2_CTRL_FLAG_NEXT_CTRL;
        for (uint32_t i = 0; i < d->ctrl_count; ++i) {
            if (d->ctrls[i].cid > cur && (found == NULL || d->ctrls[i].cid < found->cid)) {
                found = &d->ctrls[i];
            }
        }
        if (found == NULL) {
            errno = EINVAL;
            return -1;
        }
    } else {
        found = find_ctrl_by_cid(d, q->id);
        if (found == NULL) {
            errno = ESRCH;
            return -1;
        }
    }
    memset(q, 0, sizeof(*q));
    q->id = found->cid;
    q->type = found->type;
    strlcpy(q->name, found->name, sizeof(q->name));
    q->minimum = found->min;
    q->maximum = found->max;
    q->step = found->step;
    q->default_value = found->def;
    return 0;
}

static int handle_dqbuf(int fd, struct v4l2_buffer *vbuf)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_fd(fd);
    if (d == NULL || !d->streaming) {
        xSemaphoreGive(s_lock);
        errno = EPERM;
        return -1;
    }

    int64_t deadline = esp_timer_get_time() + (int64_t)d->dqbuf_timeout_ms * 1000LL;
    if (d->sensor_mode) {
        while (d->done_count == 0) {
            if (!d->streaming) {
                xSemaphoreGive(s_lock);
                errno = EPERM;
                return -1;
            }
            if (d->disconnect_after >= 0 && (int32_t)d->frames_delivered >= d->disconnect_after) {
                xSemaphoreGive(s_lock);
                errno = ENODEV;
                return -1;
            }
            int64_t rem_us = deadline - esp_timer_get_time();
            if (rem_us <= 0) {
                xSemaphoreGive(s_lock);
                errno = ETIMEDOUT;
                return -1;
            }
            TickType_t ticks = pdMS_TO_TICKS((uint32_t)((rem_us + 999LL) / 1000LL));
            if (ticks == 0) {
                ticks = 1;
            }
            SemaphoreHandle_t done_sem = d->done_sem;
            xSemaphoreGive(s_lock);
            xSemaphoreTake(done_sem, ticks);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            d = dev_by_fd(fd);
            if (d == NULL) {
                xSemaphoreGive(s_lock);
                errno = EBADF;
                return -1;
            }
        }
        uint32_t idx = d->done_ring[d->done_head];
        d->done_head = (d->done_head + 1U) % MOCK_MAX_BUFS;
        d->done_count--;
        vbuf->index = idx;
        vbuf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        vbuf->memory = V4L2_MEMORY_MMAP;
        vbuf->flags = d->slot_meta[idx].flags;
        vbuf->bytesused = d->slot_meta[idx].bytesused;
        vbuf->sequence = d->slot_meta[idx].sequence;
        vbuf->timestamp.tv_sec = (time_t)(d->slot_meta[idx].timestamp_us / 1000000LL);
        vbuf->timestamp.tv_usec = (suseconds_t)(d->slot_meta[idx].timestamp_us % 1000000LL);
        xSemaphoreGive(s_lock);
        return 0;
    }

    while (d->q_count == 0) {
        if (!d->streaming) {
            xSemaphoreGive(s_lock);
            errno = EPERM;
            return -1;
        }
        if (d->disconnect_after >= 0 && (int32_t)d->frames_delivered >= d->disconnect_after) {
            xSemaphoreGive(s_lock);
            errno = ENODEV;
            return -1;
        }
        int64_t rem_us = deadline - esp_timer_get_time();
        if (rem_us <= 0) {
            xSemaphoreGive(s_lock);
            errno = ETIMEDOUT;
            return -1;
        }
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)((rem_us + 999LL) / 1000LL));
        if (ticks == 0) {
            ticks = 1;
        }
        SemaphoreHandle_t q_sem = d->q_sem;
        xSemaphoreGive(s_lock);
        xSemaphoreTake(q_sem, ticks);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        d = dev_by_fd(fd);
        if (d == NULL) {
            xSemaphoreGive(s_lock);
            errno = EBADF;
            return -1;
        }
    }

    uint32_t delay_ms = d->frame_interval_ms;
    xSemaphoreGive(s_lock);

    /* Always yield at least 1 tick so higher-priority pump tasks never starve Lua jobs on Linux FreeRTOS. */
    TickType_t delay_ticks = pdMS_TO_TICKS(delay_ms);
    vTaskDelay(delay_ticks > 0 ? delay_ticks : 1);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    d = dev_by_fd(fd);
    if (d == NULL || !d->streaming) {
        xSemaphoreGive(s_lock);
        errno = EPERM;
        return -1;
    }
    if (d->disconnect_after >= 0 && (int32_t)d->frames_delivered >= d->disconnect_after) {
        xSemaphoreGive(s_lock);
        errno = ENODEV;
        return -1;
    }
    if (d->q_count == 0) {
        xSemaphoreGive(s_lock);
        errno = ETIMEDOUT;
        return -1;
    }

    uint32_t idx = d->q_ring[d->q_head];
    d->q_head = (d->q_head + 1U) % MOCK_MAX_BUFS;
    d->q_count--;
    d->slots[idx].queued = false;

    vbuf->index = idx;
    vbuf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vbuf->memory = V4L2_MEMORY_MMAP;

    uint32_t fl = 0, bytesused = 0, sq = 0;
    int64_t now_us = 0;
    fill_slot_frame(d, idx, &fl, &bytesused, &sq, &now_us);
    vbuf->flags = fl;
    vbuf->bytesused = bytesused;
    vbuf->sequence = sq;
    vbuf->timestamp.tv_sec = (time_t)(now_us / 1000000LL);
    vbuf->timestamp.tv_usec = (suseconds_t)(now_us % 1000000LL);
    xSemaphoreGive(s_lock);
    return 0;
}

int camera_linux_ioctl(int fd, unsigned long req, void *arg)
{
    if (req == VIDIOC_DQBUF) {
        return handle_dqbuf(fd, (struct v4l2_buffer *)arg);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_fd(fd);
    if (d == NULL) {
        xSemaphoreGive(s_lock);
        errno = EBADF;
        return -1;
    }

    int rc = 0;
    switch (req) {
    case VIDIOC_ENUM_FMT:
        rc = handle_enum_fmt(d, (struct v4l2_fmtdesc *)arg);
        break;
    case VIDIOC_ENUM_FRAMESIZES:
        rc = handle_enum_framesizes(d, (struct v4l2_frmsizeenum *)arg);
        break;
    case VIDIOC_ENUM_FRAMEINTERVALS:
        rc = handle_enum_frameintervals(d, (struct v4l2_frmivalenum *)arg);
        break;
    case VIDIOC_G_FMT: {
        struct v4l2_format *fmt = (struct v4l2_format *)arg;
        fmt->fmt.pix.width = d->width;
        fmt->fmt.pix.height = d->height;
        fmt->fmt.pix.pixelformat = d->pixel_format;
        fmt->fmt.pix.sizeimage = (uint32_t)frame_payload_bytes(d);
        break;
    }
    case VIDIOC_S_FMT:
        rc = handle_s_fmt(d, (struct v4l2_format *)arg);
        break;
    case VIDIOC_S_PARM: {
        struct v4l2_streamparm *p = (struct v4l2_streamparm *)arg;
        uint32_t den = p->parm.capture.timeperframe.denominator;
        if (p->parm.capture.timeperframe.numerator != 1 || den == 0 || den > d->fps || (d->fps % den) != 0) {
            errno = EINVAL;
            rc = -1;
        } else {
            d->fps = den;
        }
        break;
    }
    case VIDIOC_G_PARM: {
        struct v4l2_streamparm *p = (struct v4l2_streamparm *)arg;
        p->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
        p->parm.capture.timeperframe.numerator = 1;
        p->parm.capture.timeperframe.denominator = d->fps;
        break;
    }
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *rb = (struct v4l2_requestbuffers *)arg;
        if (d->inject_oom && rb->count > 0) {
            d->inject_oom = false;
            errno = ENOMEM;
            rc = -1;
            break;
        }
        free_dev_slots(d);
        if (rb->count > 0) {
            uint32_t n = rb->count > MOCK_MAX_BUFS ? MOCK_MAX_BUFS : rb->count;
            size_t bytes = frame_payload_bytes(d);
            for (uint32_t i = 0; i < n; ++i) {
                d->slots[i].buf = calloc(1, bytes);
                if (d->slots[i].buf == NULL) {
                    free_dev_slots(d);
                    errno = ENOMEM;
                    rc = -1;
                    break;
                }
                d->slots[i].len = bytes;
            }
            if (rc == 0) {
                d->buf_count = n;
                d->alloc_count++;
                rb->count = n;
            }
        }
        break;
    }
    case VIDIOC_QUERYBUF: {
        struct v4l2_buffer *vb = (struct v4l2_buffer *)arg;
        if (vb->index >= d->buf_count) {
            errno = EINVAL;
            rc = -1;
        } else {
            vb->length = (uint32_t)d->slots[vb->index].len;
            vb->m.offset = vb->index * 4096U;
        }
        break;
    }
    case VIDIOC_QBUF: {
        struct v4l2_buffer *vb = (struct v4l2_buffer *)arg;
        if (vb->index >= d->buf_count || d->slots[vb->index].queued) {
            errno = EINVAL;
            rc = -1;
        } else {
            d->slots[vb->index].queued = true;
            d->q_ring[d->q_tail] = vb->index;
            d->q_tail = (d->q_tail + 1U) % MOCK_MAX_BUFS;
            d->q_count++;
            xSemaphoreGive(d->q_sem);
        }
        break;
    }
    case VIDIOC_S_DQBUF_TIMEOUT: {
        const struct timeval *tv = (const struct timeval *)arg;
        d->dqbuf_timeout_ms = (uint32_t)(tv->tv_sec * 1000L + tv->tv_usec / 1000L);
        break;
    }
    case VIDIOC_STREAMON:
        if (d->inject_streamon_oom) {
            d->inject_streamon_oom = false;
            errno = ENOMEM;
            rc = -1;
            break;
        }
        d->streaming = true;
        break;
    case VIDIOC_STREAMOFF:
        if (!d->streaming) {
            /* Match esp_video_stop_capture(): returns invalid state without clearing q_ring when !started. */
            errno = EPERM;
            rc = -1;
            break;
        }
        d->streaming = false;
        d->q_head = 0;
        d->q_tail = 0;
        d->q_count = 0;
        d->done_head = 0;
        d->done_tail = 0;
        d->done_count = 0;
        for (uint32_t i = 0; i < d->buf_count; ++i) {
            d->slots[i].queued = false;
        }
        xSemaphoreGive(d->q_sem);
        xSemaphoreGive(d->done_sem);
        break;
    case VIDIOC_QUERY_EXT_CTRL:
        rc = handle_query_ext_ctrl(d, (struct v4l2_query_ext_ctrl *)arg);
        break;
    case VIDIOC_G_EXT_CTRLS: {
        struct v4l2_ext_controls *cs = (struct v4l2_ext_controls *)arg;
        for (uint32_t i = 0; i < cs->count; ++i) {
            mock_ctrl_t *c = find_ctrl_by_cid(d, cs->controls[i].id);
            if (c == NULL || c->write_only) {
                errno = ESRCH;
                rc = -1;
                break;
            }
            cs->controls[i].value = (int32_t)c->val;
        }
        break;
    }
    case VIDIOC_S_EXT_CTRLS: {
        struct v4l2_ext_controls *cs = (struct v4l2_ext_controls *)arg;
        for (uint32_t i = 0; i < cs->count; ++i) {
            mock_ctrl_t *c = find_ctrl_by_cid(d, cs->controls[i].id);
            if (c == NULL) {
                errno = ESRCH;
                rc = -1;
                break;
            }
            c->val = cs->controls[i].value;
        }
        break;
    }
    default:
        errno = ENOTTY;
        rc = -1;
        break;
    }

    int saved = errno;
    xSemaphoreGive(s_lock);
    errno = saved;
    return rc;
}

void *camera_linux_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    (void)addr;
    (void)prot;
    (void)flags;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_fd(fd);
    uint32_t idx = (uint32_t)(off / 4096);
    if (d != NULL && d->inject_mmap_null) {
        d->inject_mmap_null = false;
        xSemaphoreGive(s_lock);
        errno = 0;
        return NULL;
    }
    if (d == NULL || idx >= d->buf_count || d->slots[idx].buf == NULL || len > d->slots[idx].len) {
        xSemaphoreGive(s_lock);
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (!d->slots[idx].mapped) {
        d->slots[idx].mapped = true;
        d->mapped_count++;
    }
    void *ptr = d->slots[idx].buf;
    xSemaphoreGive(s_lock);
    return ptr;
}

int camera_linux_munmap(void *addr, size_t len)
{
    (void)len;
    if (addr == NULL || !s_initialized) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int d_idx = 0; d_idx < MOCK_MAX_DEVICES; ++d_idx) {
        mock_dev_t *d = &s_devs[d_idx];
        for (uint32_t i = 0; i < d->buf_count; ++i) {
            if (d->slots[i].buf == addr && d->slots[i].mapped) {
                d->slots[i].mapped = false;
                if (d->mapped_count > 0) {
                    d->mapped_count--;
                }
                xSemaphoreGive(s_lock);
                return 0;
            }
        }
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static mock_dev_t *dev_by_path(const char *path)
{
    for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
        if (strcmp(s_devs[i].path, path) == 0) {
            return &s_devs[i];
        }
    }
    return NULL;
}

static int l_mock_reset(lua_State *L)
{
    (void)L;
    mock_v4l2_reset();
    return 0;
}

static int l_mock_set_interval_ms(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    lua_Integer ms = luaL_checkinteger(L, 2);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->frame_interval_ms = ms > 0 ? (uint32_t)ms : 0;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_inject_oom(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->inject_oom = true;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_inject_disconnect_after(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    lua_Integer n = luaL_checkinteger(L, 2);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->disconnect_after = n >= 0 ? (int32_t)(d->frames_delivered + (uint32_t)n) : -1;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_inject_corrupt(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    lua_Integer n = luaL_checkinteger(L, 2);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->corrupt_next = n > 0 ? (uint32_t)n : 0;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_inject_streamon_oom(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->inject_streamon_oom = true;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_inject_mmap_null(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->inject_mmap_null = true;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_set_sensor_mode(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    bool enabled = lua_toboolean(L, 2) != 0;
    lua_Integer period_ms = luaL_optinteger(L, 3, 15);
    if (!enabled) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        mock_dev_t *d = dev_by_path(path);
        xSemaphoreGive(s_lock);
        if (d != NULL) {
            stop_sensor_task(d);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            d->sensor_mode = false;
            xSemaphoreGive(s_lock);
        }
        return 0;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mock_dev_t *d = dev_by_path(path);
    if (d != NULL) {
        d->sensor_mode = true;
        d->sensor_period_ms = period_ms > 0 ? (uint32_t)period_ms : 15U;
        if (!d->sensor_running) {
            d->sensor_stop = false;
            d->sensor_running = true;
            xSemaphoreTake(d->sensor_done_sem, 0);
            if (xTaskCreate(sensor_task, "mock_sensor", 4096, d, uxTaskPriorityGet(NULL) + 1, NULL) != pdPASS) {
                d->sensor_running = false;
                d->sensor_mode = false;
            }
        }
    }
    xSemaphoreGive(s_lock);
    return 0;
}

static int l_mock_frame_seq(lua_State *L)
{
    lua_image_frame_borrow_t borrow = {0};
    esp_err_t err = lua_image_borrow_frame(L, 1, &borrow);
    if (err != ESP_OK || borrow.data == NULL || borrow.bytes < sizeof(uint32_t)) {
        return luaL_error(L, "invalid camera frame");
    }
    uint32_t seq = (uint32_t)borrow.data[0] | ((uint32_t)borrow.data[1] << 8) |
                   ((uint32_t)borrow.data[2] << 16) | ((uint32_t)borrow.data[3] << 24);
    lua_pushinteger(L, (lua_Integer)seq);
    return 1;
}

static int l_mock_stats(lua_State *L)
{
    uint32_t backup_drops = 0;
    uint32_t alloc_count = 0;
    if (s_initialized) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < MOCK_MAX_DEVICES; ++i) {
            backup_drops += s_devs[i].backup_drops;
            alloc_count += s_devs[i].alloc_count;
        }
        xSemaphoreGive(s_lock);
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)mock_v4l2_active_fds());
    lua_setfield(L, -2, "active_fds");
    lua_pushinteger(L, (lua_Integer)mock_v4l2_mapped_buffers());
    lua_setfield(L, -2, "mapped_buffers");
    lua_pushinteger(L, (lua_Integer)backup_drops);
    lua_setfield(L, -2, "backup_drops");
    lua_pushinteger(L, (lua_Integer)alloc_count);
    lua_setfield(L, -2, "alloc_count");
    return 1;
}

int luaopen_cam_mock(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"reset",                   l_mock_reset},
        {"set_interval_ms",         l_mock_set_interval_ms},
        {"set_sensor_mode",         l_mock_set_sensor_mode},
        {"inject_oom",              l_mock_inject_oom},
        {"inject_streamon_oom",     l_mock_inject_streamon_oom},
        {"inject_mmap_null",        l_mock_inject_mmap_null},
        {"inject_disconnect_after", l_mock_inject_disconnect_after},
        {"inject_corrupt",          l_mock_inject_corrupt},
        {"frame_seq",               l_mock_frame_seq},
        {"stats",                   l_mock_stats},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}
