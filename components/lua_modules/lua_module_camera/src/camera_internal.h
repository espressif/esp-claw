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
#include "linux/videodev2.h"
#include "claw_lua_wait.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_LINUX
#include "camera_linux_v4l2.h"
#define CAM_OPEN(p, f)           camera_linux_open((p), (f))
#define CAM_CLOSE(fd)            camera_linux_close((fd))
#define CAM_IOCTL(fd, r, a)      camera_linux_ioctl((fd), (unsigned long)(r), (a))
#define CAM_MMAP(a, l, p, f, fd, o) camera_linux_mmap((a), (l), (p), (f), (fd), (o))
#define CAM_MUNMAP(a, l)         camera_linux_munmap((a), (l))
#else
#define CAM_OPEN(p, f)           open((p), (f))
#define CAM_CLOSE(fd)            close((fd))
#define CAM_IOCTL(fd, r, a)      ioctl((fd), (r), (a))
#define CAM_MMAP(a, l, p, f, fd, o) mmap((a), (l), (p), (f), (fd), (o))
#define CAM_MUNMAP(a, l)         munmap((a), (l))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define CAMERA_MAX_BUFFERS           8U
#define CAMERA_DEFAULT_BUFFERS       CONFIG_LUA_MODULE_CAMERA_BUFFER_COUNT
#define CAMERA_DEFAULT_TIMEOUT_MS    5000U
#define CAMERA_SETTLE_MAX            16U
#define CAMERA_MAX_PREFERRED_FORMATS 16U
#define CAMERA_MAX_CONTROLS          16U
#define CAMERA_MAX_ACTIVE_STREAMS    4U
#define CAMERA_DEV_PATH_MAX          32U
#define CAMERA_PUMP_SLICE_MS         100U
#define CAMERA_PUMP_STACK_SIZE       5120U
#define CAMERA_MAX_PROBE_FORMATS     8U
#define CAMERA_MAX_PROBE_SIZES       24U
#define CAMERA_MAX_PROBE_FPS         8U

typedef enum {
    CAM_ERR_OK = 0,
    CAM_ERR_NOT_FOUND,
    CAM_ERR_BUSY,
    CAM_ERR_UNSUPPORTED,
    CAM_ERR_NO_MEM,
    CAM_ERR_TIMEOUT,
    CAM_ERR_DISCONNECTED,
    CAM_ERR_DRIVER,
} camera_err_code_t;

typedef struct {
    camera_err_code_t code;
    char message[128];
} camera_err_t;

typedef enum {
    CAMERA_POLICY_LATEST = 0,
    CAMERA_POLICY_FIFO,
} camera_policy_t;

typedef enum {
    CAMERA_STATE_CONFIGURED = 0,
    CAMERA_STATE_STREAMING,
    CAMERA_STATE_DRAINING,
    CAMERA_STATE_FAULTED,
    CAMERA_STATE_CLOSED,
} camera_state_t;

typedef struct {
    char name[24];
    uint32_t cid;
    bool is_bool;
    int64_t min;
    int64_t max;
    uint64_t step;
    int64_t default_val;
} camera_ctrl_desc_t;

typedef struct {
    char name[24];
    bool is_bool;
    int64_t value;
} camera_ctrl_init_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t preferred_formats[CAMERA_MAX_PREFERRED_FORMATS];
    size_t preferred_format_count;
    bool nearest;
    uint32_t fps;
    uint32_t buffers;
    camera_policy_t policy;
    uint32_t settle;
    bool start;
    camera_ctrl_init_t controls[CAMERA_MAX_CONTROLS];
    size_t control_count;
} camera_open_cfg_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t fps_count;
    double fps[CAMERA_MAX_PROBE_FPS];
} camera_probe_size_t;

typedef struct {
    uint32_t pixel_format;
    char format[5];
    char description[32];
    bool compressed;
    bool emulated;
    uint32_t size_count;
    camera_probe_size_t sizes[CAMERA_MAX_PROBE_SIZES];
    bool has_range;
    uint32_t min_width;
    uint32_t max_width;
    uint32_t step_width;
    uint32_t min_height;
    uint32_t max_height;
    uint32_t step_height;
} camera_probe_format_t;

typedef struct {
    uint32_t format_count;
    camera_probe_format_t formats[CAMERA_MAX_PROBE_FORMATS];
    uint32_t control_count;
    camera_ctrl_desc_t controls[CAMERA_MAX_CONTROLS];
} camera_probe_result_t;

typedef struct {
    char path[CAMERA_DEV_PATH_MAX];
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    char format[5];
    uint32_t fps;
    uint32_t buffers;
    camera_policy_t policy;
    camera_state_t state;
    uint32_t borrowed_frames;
} camera_stream_info_t;

typedef struct {
    uint64_t captured;
    uint64_t dropped;
    uint64_t errors;
    uint64_t timeouts;
} camera_stream_stats_t;

typedef struct camera_stream camera_stream_t;

typedef struct {
    uint8_t *data;
    size_t bytes;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    char format[5];
    int64_t timestamp_us;
    camera_stream_t *stream;
} camera_frame_t;

typedef struct {
    const char *name;
    uint32_t cid;
} camera_ctrl_map_t;

const char *camera_err_code_str(camera_err_code_t code);
const char *camera_state_str(camera_state_t state);
const char *camera_policy_str(camera_policy_t policy);
void camera_err_set(camera_err_t *err, camera_err_code_t code, const char *fmt, ...);
const camera_ctrl_map_t *camera_v4l2_find_ctrl_by_name(const char *name);
const char *camera_v4l2_find_name_by_cid(uint32_t cid);
void camera_fourcc_to_str(uint32_t pixel_format, char out[5]);

/* V4L2 low-level operations (camera_v4l2.c) */
camera_err_code_t camera_v4l2_errno_to_code(int err_no);
int camera_v4l2_open_fd(const char *dev_path, camera_err_t *err);
void camera_v4l2_close_fd(int fd);
bool camera_v4l2_set_format(int fd, uint32_t pixel_format, uint32_t width, uint32_t height,
                            uint32_t *out_format, uint32_t *out_width, uint32_t *out_height,
                            uint32_t *out_sizeimage, camera_err_t *err);
bool camera_v4l2_set_fps(int fd, uint32_t fps, camera_err_t *err);
uint32_t camera_v4l2_get_fps(int fd);
bool camera_v4l2_alloc_buffers(int fd, uint32_t req_count, uint8_t **buffers, size_t *lengths,
                               uint32_t *out_count, camera_err_t *err);
void camera_v4l2_free_buffers(int fd, uint8_t **buffers, size_t *lengths, uint32_t count);
bool camera_v4l2_qbuf(int fd, struct v4l2_buffer *vbuf, camera_err_t *err);
bool camera_v4l2_set_dqbuf_timeout(int fd, uint32_t timeout_ms, camera_err_t *err);
esp_err_t camera_v4l2_dqbuf(int fd, struct v4l2_buffer *vbuf, camera_err_t *err);
int64_t camera_v4l2_buffer_timestamp_us(const struct v4l2_buffer *vbuf);
bool camera_v4l2_streamon(int fd, camera_err_t *err);
bool camera_v4l2_streamoff(int fd, camera_err_t *err);
void camera_v4l2_query_controls(int fd, camera_ctrl_desc_t *out, uint32_t max_count, uint32_t *out_count);
bool camera_v4l2_get_control(int fd, const camera_ctrl_desc_t *desc, int64_t *out_value, camera_err_t *err);
bool camera_v4l2_set_control(int fd, const camera_ctrl_desc_t *desc, int64_t value, camera_err_t *err);

/* Device probe and format/size negotiation (camera_probe.c) */
bool camera_probe_device(const char *dev_path, camera_probe_result_t **out_result, camera_err_t *err);
void camera_probe_free(camera_probe_result_t *result);
bool camera_negotiate_format_size(int fd, uint32_t req_width, uint32_t req_height,
                                  const uint32_t *preferred_formats, size_t preferred_count,
                                  bool nearest, uint32_t *out_fourcc,
                                  uint32_t *out_width, uint32_t *out_height, camera_err_t *err);

/* Stream lifecycle and zero-deadlock buffer engine (camera_stream.c) */
bool camera_stream_open(lua_State *L, const char *dev_path, bool removable, const camera_open_cfg_t *cfg,
                        camera_stream_t **out_stream, camera_err_t *err);
bool camera_stream_start(camera_stream_t *stream, camera_err_t *err);
bool camera_stream_stop(camera_stream_t *stream, camera_err_t *err);
bool camera_stream_reconfigure(camera_stream_t *stream, const camera_open_cfg_t *cfg, camera_err_t *err);
bool camera_stream_try_acquire_frame(camera_stream_t *stream, camera_frame_t *out_frame, camera_err_t *err);
void camera_stream_release_frame(camera_stream_t *stream, const uint8_t *data);
void camera_stream_detach(camera_stream_t *stream);
void camera_stream_retain(camera_stream_t *stream);
void camera_stream_unref(camera_stream_t *stream);
bool camera_stream_get_control(camera_stream_t *stream, const char *name, bool *out_is_bool,
                               int64_t *out_value, camera_err_t *err);
bool camera_stream_set_control(camera_stream_t *stream, const char *name, bool has_bool,
                               bool bool_val, int64_t int_val, camera_err_t *err);
void camera_stream_get_controls(camera_stream_t *stream, camera_ctrl_desc_t *out, uint32_t max_count, uint32_t *out_count);
void camera_stream_get_info(camera_stream_t *stream, camera_stream_info_t *out);
void camera_stream_get_stats(camera_stream_t *stream, camera_stream_stats_t *out);
void camera_stream_record_timeout(camera_stream_t *stream);
void camera_stream_wait_source(camera_stream_t *stream, claw_lua_wait_source_t *out);
void camera_stream_init_reconf_cfg(camera_stream_t *stream, camera_open_cfg_t *out_cfg);
bool camera_path_acquire(const char *dev_path, camera_err_t *err);
void camera_path_release(const char *dev_path);

#ifdef __cplusplus
}
#endif
