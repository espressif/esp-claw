/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

#include "camera_internal.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_ioctl.h"
#include "linux/v4l2-controls.h"

static const char *TAG = "camera_v4l2";

static const camera_ctrl_map_t s_ctrl_map[] = {
    {"brightness",         V4L2_CID_BRIGHTNESS},
    {"contrast",           V4L2_CID_CONTRAST},
    {"saturation",         V4L2_CID_SATURATION},
    {"hue",                V4L2_CID_HUE},
    {"awb",                V4L2_CID_AUTO_WHITE_BALANCE},
    {"auto_gain",          V4L2_CID_AUTOGAIN},
    {"gain",               V4L2_CID_GAIN},
    {"hmirror",            V4L2_CID_HFLIP},
    {"vflip",              V4L2_CID_VFLIP},
    {"white_balance_temp", V4L2_CID_WHITE_BALANCE_TEMPERATURE},
    {"sharpness",          V4L2_CID_SHARPNESS},
    {"auto_exposure",      V4L2_CID_EXPOSURE_AUTO},
    {"exposure",           V4L2_CID_EXPOSURE_ABSOLUTE},
    {"jpeg_quality",       V4L2_CID_JPEG_COMPRESSION_QUALITY},
};

const char *camera_err_code_str(camera_err_code_t code)
{
    switch (code) {
    case CAM_ERR_NOT_FOUND:
        return "not_found";
    case CAM_ERR_BUSY:
        return "busy";
    case CAM_ERR_UNSUPPORTED:
        return "unsupported";
    case CAM_ERR_NO_MEM:
        return "no_mem";
    case CAM_ERR_TIMEOUT:
        return "timeout";
    case CAM_ERR_DISCONNECTED:
        return "disconnected";
    case CAM_ERR_DRIVER:
    default:
        return "driver_error";
    }
}

const char *camera_state_str(camera_state_t state)
{
    switch (state) {
    case CAMERA_STATE_CONFIGURED:
        return "configured";
    case CAMERA_STATE_STREAMING:
        return "streaming";
    case CAMERA_STATE_DRAINING:
        return "draining";
    case CAMERA_STATE_FAULTED:
        return "faulted";
    case CAMERA_STATE_CLOSED:
    default:
        return "closed";
    }
}

const char *camera_policy_str(camera_policy_t policy)
{
    return policy == CAMERA_POLICY_FIFO ? "fifo" : "latest";
}

void camera_err_set(camera_err_t *err, camera_err_code_t code, const char *fmt, ...)
{
    if (err == NULL) {
        return;
    }
    err->code = code;
    if (fmt == NULL) {
        err->message[0] = '\0';
        return;
    }
    va_list args;
    va_start(args, fmt);
    vsnprintf(err->message, sizeof(err->message), fmt, args);
    va_end(args);
}

const camera_ctrl_map_t *camera_v4l2_find_ctrl_by_name(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(s_ctrl_map) / sizeof(s_ctrl_map[0]); ++i) {
        if (strcmp(s_ctrl_map[i].name, name) == 0) {
            return &s_ctrl_map[i];
        }
    }
    return NULL;
}

const char *camera_v4l2_find_name_by_cid(uint32_t cid)
{
    for (size_t i = 0; i < sizeof(s_ctrl_map) / sizeof(s_ctrl_map[0]); ++i) {
        if (s_ctrl_map[i].cid == cid) {
            return s_ctrl_map[i].name;
        }
    }
    return NULL;
}

void camera_fourcc_to_str(uint32_t pixel_format, char out[5])
{
    out[0] = (char)(pixel_format & 0xff);
    out[1] = (char)((pixel_format >> 8) & 0xff);
    out[2] = (char)((pixel_format >> 16) & 0xff);
    out[3] = (char)((pixel_format >> 24) & 0xff);
    out[4] = '\0';
    for (int i = 0; i < 4; ++i) {
        if (out[i] < 32 || out[i] > 126) {
            out[i] = '.';
        }
    }
}

camera_err_code_t camera_v4l2_errno_to_code(int err_no)
{
    switch (err_no) {
    case ENOENT:
        return CAM_ERR_NOT_FOUND;
    case ENODEV:
    case ENXIO:
        return CAM_ERR_DISCONNECTED;
    case EBUSY:
        return CAM_ERR_BUSY;
    case ENOMEM:
        return CAM_ERR_NO_MEM;
    case ETIMEDOUT:
        return CAM_ERR_TIMEOUT;
    case EINVAL:
    case ENOTTY:
    case ENOSYS:
    case ESRCH:
    case ENOTSUP:
#if defined(EOPNOTSUPP) && (EOPNOTSUPP != ENOTSUP)
    case EOPNOTSUPP:
#endif
        return CAM_ERR_UNSUPPORTED;
    default:
        return CAM_ERR_DRIVER;
    }
}

static void camera_log_heap(const char *what)
{
#if CONFIG_IDF_TARGET_LINUX
    ESP_LOGE(TAG, "%s: internal=%u(%u)", what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#else
    ESP_LOGE(TAG, "%s: internal=%u(%u) psram=%u(%u)", what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#endif
}

static void camera_apply_compressed_sizeimage(struct v4l2_format *format)
{
    const uint32_t min_size = 40000U;
    const uint32_t ratio = 6U;
    const uint32_t source_bpp = 16U;

    if (format == NULL || format->fmt.pix.sizeimage != 0) {
        return;
    }
    uint32_t pf = format->fmt.pix.pixelformat;
    if (pf != V4L2_PIX_FMT_JPEG && pf != V4L2_PIX_FMT_MJPEG && pf != V4L2_PIX_FMT_H264) {
        return;
    }
    if (format->fmt.pix.width == 0 || format->fmt.pix.height == 0) {
        return;
    }
    uint64_t pixels = (uint64_t)format->fmt.pix.width * format->fmt.pix.height;
    if (pixels == 0 || pixels > UINT32_MAX) {
        return;
    }
    /* esp_video allocates DMA buffers using sizeimage; provide a safe compressed estimate if unset. */
    uint64_t size = ((pixels * source_bpp / 8U) + ratio - 1U) / ratio;
    if (size < min_size) {
        size = min_size;
    }
    if (size <= UINT32_MAX) {
        format->fmt.pix.sizeimage = (uint32_t)size;
    }
}

int camera_v4l2_open_fd(const char *dev_path, camera_err_t *err)
{
    if (dev_path == NULL || dev_path[0] == '\0') {
        camera_err_set(err, CAM_ERR_NOT_FOUND, "invalid camera device path");
        return -1;
    }
    int fd = CAM_OPEN(dev_path, O_RDWR);
    if (fd < 0) {
        int saved = errno;
        ESP_LOGE(TAG, "open(%s) failed (errno=%d)", dev_path, saved);
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "cannot open %s (errno=%d)", dev_path, saved);
        return -1;
    }
    return fd;
}

void camera_v4l2_close_fd(int fd)
{
    if (fd >= 0) {
        CAM_CLOSE(fd);
    }
}

bool camera_v4l2_set_format(int fd, uint32_t pixel_format, uint32_t width, uint32_t height,
                            uint32_t *out_format, uint32_t *out_width, uint32_t *out_height,
                            uint32_t *out_sizeimage, camera_err_t *err)
{
    struct v4l2_format fmt = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
    };
    if (CAM_IOCTL(fd, VIDIOC_G_FMT, &fmt) != 0) {
        int saved = errno;
        ESP_LOGE(TAG, "VIDIOC_G_FMT failed (errno=%d)", saved);
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_G_FMT failed (errno=%d)", saved);
        return false;
    }

    uint32_t target_fmt = pixel_format != 0 ? pixel_format : fmt.fmt.pix.pixelformat;
    uint32_t target_w = width != 0 ? width : fmt.fmt.pix.width;
    uint32_t target_h = height != 0 ? height : fmt.fmt.pix.height;

    /* Reset sizeimage whenever format or size changes so S_FMT does not carry over stale buffer sizes. */
    if (target_fmt != fmt.fmt.pix.pixelformat || target_w != fmt.fmt.pix.width || target_h != fmt.fmt.pix.height) {
        fmt.fmt.pix.sizeimage = 0;
    }
    fmt.fmt.pix.pixelformat = target_fmt;
    fmt.fmt.pix.width = target_w;
    fmt.fmt.pix.height = target_h;
    camera_apply_compressed_sizeimage(&fmt);

    if (CAM_IOCTL(fd, VIDIOC_S_FMT, &fmt) != 0) {
        int saved = errno;
        char fcc[5];
        camera_fourcc_to_str(target_fmt, fcc);
        ESP_LOGE(TAG, "VIDIOC_S_FMT %ux%u %s failed (errno=%d)",
                 (unsigned)target_w, (unsigned)target_h, fcc, saved);
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "format %s %ux%u rejected (errno=%d)",
                       fcc, (unsigned)target_w, (unsigned)target_h, saved);
        return false;
    }

    if (out_format != NULL) {
        *out_format = fmt.fmt.pix.pixelformat;
    }
    if (out_width != NULL) {
        *out_width = fmt.fmt.pix.width;
    }
    if (out_height != NULL) {
        *out_height = fmt.fmt.pix.height;
    }
    if (out_sizeimage != NULL) {
        *out_sizeimage = fmt.fmt.pix.sizeimage;
    }
    return true;
}

bool camera_v4l2_set_fps(int fd, uint32_t fps, camera_err_t *err)
{
    if (fps == 0) {
        return true;
    }
    struct v4l2_streamparm sparm = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
    };
    sparm.parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
    sparm.parm.capture.timeperframe.numerator = 1;
    sparm.parm.capture.timeperframe.denominator = fps;
    if (CAM_IOCTL(fd, VIDIOC_S_PARM, &sparm) != 0) {
        int saved = errno;
        camera_err_set(err, CAM_ERR_UNSUPPORTED, "fps=%u rejected by driver (errno=%d)", (unsigned)fps, saved);
        return false;
    }
    return true;
}

uint32_t camera_v4l2_get_fps(int fd)
{
    struct v4l2_streamparm sparm = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
    };
    if (CAM_IOCTL(fd, VIDIOC_G_PARM, &sparm) != 0) {
        return 0;
    }
    uint32_t num = sparm.parm.capture.timeperframe.numerator;
    uint32_t den = sparm.parm.capture.timeperframe.denominator;
    if (num == 0 || den == 0) {
        return 0;
    }
    return (den + num / 2U) / num;
}

bool camera_v4l2_alloc_buffers(int fd, uint32_t req_count, uint8_t **buffers, size_t *lengths,
                               uint32_t *out_count, camera_err_t *err)
{
    struct v4l2_requestbuffers req = {
        .count = req_count,
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };
    if (CAM_IOCTL(fd, VIDIOC_REQBUFS, &req) != 0) {
        int saved = errno;
        ESP_LOGE(TAG, "VIDIOC_REQBUFS(%u) failed (errno=%d)", (unsigned)req_count, saved);
        if (saved == ENOMEM) {
            camera_log_heap("VIDIOC_REQBUFS");
        }
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "buffer allocation failed (errno=%d)", saved);
        return false;
    }
    if (req.count == 0) {
        camera_log_heap("VIDIOC_REQBUFS returned 0");
        camera_err_set(err, CAM_ERR_NO_MEM, "driver allocated 0 buffers");
        return false;
    }

    uint32_t count = req.count > req_count ? req_count : req.count;
    for (uint32_t i = 0; i < count; ++i) {
        struct v4l2_buffer buf = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
            .index = i,
        };
        if (CAM_IOCTL(fd, VIDIOC_QUERYBUF, &buf) != 0) {
            int saved = errno;
            ESP_LOGE(TAG, "VIDIOC_QUERYBUF(%u) failed (errno=%d)", (unsigned)i, saved);
            camera_v4l2_free_buffers(fd, buffers, lengths, i);
            camera_err_set(err, CAM_ERR_DRIVER, "VIDIOC_QUERYBUF failed (errno=%d)", saved);
            return false;
        }
        void *mapped = CAM_MMAP(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
        if (mapped == MAP_FAILED || mapped == NULL) {
            int saved = errno;
            if (saved == 0) {
                saved = ENOMEM;
            }
            ESP_LOGE(TAG, "mmap buffer %u failed (errno=%d)", (unsigned)i, saved);
            if (saved == ENOMEM) {
                camera_log_heap("mmap camera buffer");
            }
            camera_v4l2_free_buffers(fd, buffers, lengths, i);
            camera_err_set(err, CAM_ERR_NO_MEM, "mmap buffer failed (errno=%d)", saved);
            return false;
        }
        buffers[i] = (uint8_t *)mapped;
        lengths[i] = buf.length;
    }
    *out_count = count;
    return true;
}

void camera_v4l2_free_buffers(int fd, uint8_t **buffers, size_t *lengths, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (buffers[i] != NULL) {
            CAM_MUNMAP(buffers[i], lengths[i]);
            buffers[i] = NULL;
        }
        lengths[i] = 0;
    }
    if (fd >= 0) {
        struct v4l2_requestbuffers req = {
            .count = 0,
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
        };
        if (CAM_IOCTL(fd, VIDIOC_REQBUFS, &req) != 0) {
            ESP_LOGW(TAG, "VIDIOC_REQBUFS(0) failed (errno=%d)", errno);
        }
    }
}

bool camera_v4l2_qbuf(int fd, struct v4l2_buffer *vbuf, camera_err_t *err)
{
    if (CAM_IOCTL(fd, VIDIOC_QBUF, vbuf) != 0) {
        int saved = errno;
        ESP_LOGW(TAG, "VIDIOC_QBUF(%u) failed (errno=%d)", (unsigned)vbuf->index, saved);
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_QBUF failed (errno=%d)", saved);
        return false;
    }
    return true;
}

bool camera_v4l2_set_dqbuf_timeout(int fd, uint32_t timeout_ms, camera_err_t *err)
{
    struct timeval tv = {
        .tv_sec = (time_t)(timeout_ms / 1000U),
        .tv_usec = (suseconds_t)((timeout_ms % 1000U) * 1000U),
    };
    if (CAM_IOCTL(fd, VIDIOC_S_DQBUF_TIMEOUT, &tv) != 0) {
        int saved = errno;
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_S_DQBUF_TIMEOUT failed (errno=%d)", saved);
        return false;
    }
    return true;
}

esp_err_t camera_v4l2_dqbuf(int fd, struct v4l2_buffer *vbuf, camera_err_t *err)
{
    memset(vbuf, 0, sizeof(*vbuf));
    vbuf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vbuf->memory = V4L2_MEMORY_MMAP;
    if (CAM_IOCTL(fd, VIDIOC_DQBUF, vbuf) != 0) {
        int saved = errno;
        if (saved == ETIMEDOUT || saved == EAGAIN) {
            return ESP_ERR_TIMEOUT;
        }
        /* esp_video collapses EPERM on timeout/shutdown in some paths; caller checks stop state. */
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_DQBUF failed (errno=%d)", saved);
        return ESP_FAIL;
    }
    return ESP_OK;
}

int64_t camera_v4l2_buffer_timestamp_us(const struct v4l2_buffer *vbuf)
{
    if (vbuf != NULL && (vbuf->timestamp.tv_sec != 0 || vbuf->timestamp.tv_usec != 0)) {
        return (int64_t)vbuf->timestamp.tv_sec * 1000000LL + (int64_t)vbuf->timestamp.tv_usec;
    }
    return esp_timer_get_time();
}

bool camera_v4l2_streamon(int fd, camera_err_t *err)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (CAM_IOCTL(fd, VIDIOC_STREAMON, &type) != 0) {
        int saved = errno;
        ESP_LOGE(TAG, "VIDIOC_STREAMON failed (errno=%d)", saved);
        if (saved == ENOMEM) {
            camera_log_heap("VIDIOC_STREAMON");
        }
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_STREAMON failed (errno=%d)", saved);
        return false;
    }
    return true;
}

bool camera_v4l2_streamoff(int fd, camera_err_t *err)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (CAM_IOCTL(fd, VIDIOC_STREAMOFF, &type) != 0) {
        int saved = errno;
        ESP_LOGW(TAG, "VIDIOC_STREAMOFF failed (errno=%d)", saved);
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_STREAMOFF failed (errno=%d)", saved);
        return false;
    }
    return true;
}

void camera_v4l2_query_controls(int fd, camera_ctrl_desc_t *out, uint32_t max_count, uint32_t *out_count)
{
    *out_count = 0;
    if (fd < 0 || out == NULL || max_count == 0) {
        return;
    }

    uint32_t next_id = V4L2_CTRL_FLAG_NEXT_CTRL;
    while (*out_count < max_count) {
        struct v4l2_query_ext_ctrl qctrl = {
            .id = next_id,
        };
        if (CAM_IOCTL(fd, VIDIOC_QUERY_EXT_CTRL, &qctrl) != 0) {
            break;
        }
        next_id = qctrl.id | V4L2_CTRL_FLAG_NEXT_CTRL;
        if (qctrl.flags & V4L2_CTRL_FLAG_DISABLED) {
            continue;
        }
        const char *name = camera_v4l2_find_name_by_cid(qctrl.id);
        if (name == NULL) {
            continue;
        }
        camera_ctrl_desc_t *dst = &out[(*out_count)++];
        memset(dst, 0, sizeof(*dst));
        strlcpy(dst->name, name, sizeof(dst->name));
        dst->cid = qctrl.id;
        dst->is_bool = (qctrl.type == V4L2_CTRL_TYPE_BOOLEAN) ||
                       (qctrl.minimum == 0 && qctrl.maximum == 1 && qctrl.step == 1 &&
                        (qctrl.id == V4L2_CID_VFLIP || qctrl.id == V4L2_CID_HFLIP ||
                         qctrl.id == V4L2_CID_AUTOGAIN || qctrl.id == V4L2_CID_AUTO_WHITE_BALANCE));
        dst->min = qctrl.minimum;
        dst->max = qctrl.maximum;
        dst->step = qctrl.step;
        dst->default_val = qctrl.default_value;
    }
}

bool camera_v4l2_get_control(int fd, const camera_ctrl_desc_t *desc, int64_t *out_value, camera_err_t *err)
{
    struct v4l2_ext_control ctrl = {
        .id = desc->cid,
    };
    struct v4l2_ext_controls ctrls = {
        .ctrl_class = V4L2_CTRL_ID2CLASS(desc->cid),
        .count = 1,
        .controls = &ctrl,
    };
    if (CAM_IOCTL(fd, VIDIOC_G_EXT_CTRLS, &ctrls) != 0) {
        int saved = errno;
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "get control '%s' failed (errno=%d)", desc->name, saved);
        return false;
    }
    *out_value = ctrl.value;
    return true;
}

bool camera_v4l2_set_control(int fd, const camera_ctrl_desc_t *desc, int64_t value, camera_err_t *err)
{
    if (value < desc->min || value > desc->max) {
        camera_err_set(err, CAM_ERR_UNSUPPORTED, "control '%s' value %" PRId64 " out of [%" PRId64 ", %" PRId64 "]",
                       desc->name, value, desc->min, desc->max);
        return false;
    }
    struct v4l2_ext_control ctrl = {
        .id = desc->cid,
        .value = (int32_t)value,
    };
    struct v4l2_ext_controls ctrls = {
        .ctrl_class = V4L2_CTRL_ID2CLASS(desc->cid),
        .count = 1,
        .controls = &ctrl,
    };
    if (CAM_IOCTL(fd, VIDIOC_S_EXT_CTRLS, &ctrls) != 0) {
        int saved = errno;
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "set control '%s' failed (errno=%d)", desc->name, saved);
        return false;
    }
    return true;
}
