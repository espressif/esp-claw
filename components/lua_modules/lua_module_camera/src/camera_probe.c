/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include "camera_internal.h"
#include "esp_log.h"

static const char *TAG = "camera_probe";

static uint32_t abs_diff_u32(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static uint32_t clamp_u32(uint32_t val, uint32_t min_val, uint32_t max_val)
{
    if (val < min_val) {
        return min_val;
    }
    if (val > max_val) {
        return max_val;
    }
    return val;
}

static uint32_t round_to_step(uint32_t val, uint32_t min_val, uint32_t max_val, uint32_t step)
{
    uint32_t clamped = clamp_u32(val, min_val, max_val);
    if (step == 0 || clamped <= min_val) {
        return clamped;
    }
    uint32_t offset = clamped - min_val;
    uint32_t lower = min_val + (offset / step) * step;
    uint32_t upper = lower <= UINT32_MAX - step ? lower + step : max_val;
    if (upper > max_val) {
        upper = max_val;
    }
    return abs_diff_u32(clamped, lower) <= abs_diff_u32(clamped, upper) ? lower : upper;
}

static uint64_t score_size(uint32_t w, uint32_t h, uint32_t tw, uint32_t th)
{
    uint64_t dw = abs_diff_u32(w, tw);
    uint64_t dh = abs_diff_u32(h, th);
    uint64_t area = (uint64_t)w * (uint64_t)h;
    uint64_t tarea = (uint64_t)tw * (uint64_t)th;
    uint64_t da = area > tarea ? area - tarea : tarea - area;
    return (dw * dw) + (dh * dh) + (da / 4U);
}

static bool is_enum_end_errno(int err_no)
{
    return err_no == EINVAL || err_no == ENOTTY || err_no == ESRCH || err_no == ENODEV;
}

static bool find_closest_size_fd(int fd, uint32_t pixel_format, uint32_t tw, uint32_t th,
                                 uint32_t *out_w, uint32_t *out_h)
{
    bool found = false;
    uint64_t best_score = UINT64_MAX;
    uint32_t best_w = 0;
    uint32_t best_h = 0;

    for (uint32_t idx = 0; ; ++idx) {
        struct v4l2_frmsizeenum fsz = {
            .index = idx,
            .pixel_format = pixel_format,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FRAMESIZES, &fsz) != 0) {
            break;
        }
        if (fsz.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            if (fsz.discrete.width > 0 && fsz.discrete.height > 0) {
                uint64_t sc = score_size(fsz.discrete.width, fsz.discrete.height, tw, th);
                if (!found || sc < best_score) {
                    found = true;
                    best_score = sc;
                    best_w = fsz.discrete.width;
                    best_h = fsz.discrete.height;
                }
            }
        } else if (fsz.type == V4L2_FRMSIZE_TYPE_STEPWISE || fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS) {
            uint32_t sw = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_width;
            uint32_t sh = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_height;
            uint32_t w = round_to_step(tw, fsz.stepwise.min_width, fsz.stepwise.max_width, sw);
            uint32_t h = round_to_step(th, fsz.stepwise.min_height, fsz.stepwise.max_height, sh);
            if (w > 0 && h > 0) {
                uint64_t sc = score_size(w, h, tw, th);
                if (!found || sc < best_score) {
                    found = true;
                    best_score = sc;
                    best_w = w;
                    best_h = h;
                }
            }
            /* Stepwise/continuous descriptors are returned as a single entry at index 0. */
            break;
        } else {
            break;
        }
    }

    if (!found) {
        return false;
    }
    *out_w = best_w;
    *out_h = best_h;
    return true;
}

static bool find_first_discrete_size_fd(int fd, uint32_t pixel_format, uint32_t *out_w, uint32_t *out_h)
{
    for (uint32_t idx = 0; ; ++idx) {
        struct v4l2_frmsizeenum fsz = {
            .index = idx,
            .pixel_format = pixel_format,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FRAMESIZES, &fsz) != 0) {
            return false;
        }
        if (fsz.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
            return false;
        }
        if (fsz.discrete.width > 0 && fsz.discrete.height > 0) {
            *out_w = fsz.discrete.width;
            *out_h = fsz.discrete.height;
            return true;
        }
    }
}

typedef enum {
    SIZE_MATCH_NONE = 0,
    SIZE_MATCH_EXACT,
    SIZE_MATCH_NO_INFO,
} size_match_t;

static size_match_t check_size_support_fd(int fd, uint32_t pixel_format, uint32_t tw, uint32_t th)
{
    bool saw_entry = false;
    for (uint32_t idx = 0; ; ++idx) {
        struct v4l2_frmsizeenum fsz = {
            .index = idx,
            .pixel_format = pixel_format,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FRAMESIZES, &fsz) != 0) {
            break;
        }
        saw_entry = true;
        if (fsz.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            if (fsz.discrete.width == tw && fsz.discrete.height == th) {
                return SIZE_MATCH_EXACT;
            }
        } else if (fsz.type == V4L2_FRMSIZE_TYPE_STEPWISE || fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS) {
            uint32_t sw = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_width;
            uint32_t sh = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_height;
            if (tw >= fsz.stepwise.min_width && tw <= fsz.stepwise.max_width &&
                    th >= fsz.stepwise.min_height && th <= fsz.stepwise.max_height &&
                    (sw <= 1 || ((tw - fsz.stepwise.min_width) % sw) == 0) &&
                    (sh <= 1 || ((th - fsz.stepwise.min_height) % sh) == 0)) {
                return SIZE_MATCH_EXACT;
            }
            break;
        } else {
            break;
        }
    }
    return saw_entry ? SIZE_MATCH_NONE : SIZE_MATCH_NO_INFO;
}

static bool collect_matched_formats_fd(int fd, const uint32_t *preferred, size_t count,
                                       uint32_t *out_matched, size_t *out_matched_count,
                                       camera_err_t *err)
{
    uint32_t avail_fmts[CAMERA_MAX_PROBE_FORMATS] = {0};
    size_t avail_count = 0;
    char avail[64] = {0};
    size_t written = 0;

    for (uint32_t idx = 0; ; ++idx) {
        struct v4l2_fmtdesc desc = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .index = idx,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FMT, &desc) != 0) {
            int saved = errno;
            if (is_enum_end_errno(saved)) {
                break;
            }
            camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_ENUM_FMT failed (errno=%d)", saved);
            return false;
        }
        if (avail_count < CAMERA_MAX_PROBE_FORMATS) {
            avail_fmts[avail_count++] = desc.pixelformat;
        }
        char fcc[5];
        camera_fourcc_to_str(desc.pixelformat, fcc);
        if (written < sizeof(avail) - 1) {
            int n = snprintf(avail + written, sizeof(avail) - written, "%s%s", written == 0 ? "" : ",", fcc);
            if (n > 0) {
                written += (size_t)n < (sizeof(avail) - written) ? (size_t)n : (sizeof(avail) - written - 1);
            }
        }
    }

    size_t matched = 0;
    for (size_t p = 0; p < count; ++p) {
        for (size_t a = 0; a < avail_count; ++a) {
            if (preferred[p] == avail_fmts[a]) {
                out_matched[matched++] = preferred[p];
                break;
            }
        }
    }

    if (matched == 0) {
        if (avail[0] != '\0') {
            camera_err_set(err, CAM_ERR_UNSUPPORTED, "requested format unsupported; sensor offers {%s}", avail);
        } else {
            camera_err_set(err, CAM_ERR_UNSUPPORTED, "sensor advertised no capture formats");
        }
        return false;
    }
    *out_matched_count = matched;
    return true;
}

bool camera_negotiate_format_size(int fd, uint32_t req_width, uint32_t req_height,
                                  const uint32_t *preferred_formats, size_t preferred_count,
                                  bool nearest, uint32_t *out_fourcc,
                                  uint32_t *out_width, uint32_t *out_height, camera_err_t *err)
{
    struct v4l2_format cur = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
    };
    if (CAM_IOCTL(fd, VIDIOC_G_FMT, &cur) != 0) {
        int saved = errno;
        camera_err_set(err, camera_v4l2_errno_to_code(saved), "VIDIOC_G_FMT failed (errno=%d)", saved);
        return false;
    }

    uint32_t chosen_fmt = cur.fmt.pix.pixelformat;
    uint32_t target_w = req_width;
    uint32_t target_h = req_height;

    if (preferred_formats != NULL && preferred_count > 0) {
        uint32_t matched_fmts[CAMERA_MAX_PREFERRED_FORMATS] = {0};
        size_t matched_count = 0;
        if (!collect_matched_formats_fd(fd, preferred_formats, preferred_count,
                                        matched_fmts, &matched_count, err)) {
            return false;
        }

        if (req_width == 0 && req_height == 0) {
            /* Keep device default dimensions when compatible; otherwise pick first supported discrete size. */
            chosen_fmt = matched_fmts[0];
            uint32_t def_w = cur.fmt.pix.width;
            uint32_t def_h = cur.fmt.pix.height;
            if (def_w > 0 && def_h > 0 &&
                    check_size_support_fd(fd, chosen_fmt, def_w, def_h) != SIZE_MATCH_NONE) {
                target_w = def_w;
                target_h = def_h;
            } else {
                uint32_t fw = 0;
                uint32_t fh = 0;
                if (find_first_discrete_size_fd(fd, chosen_fmt, &fw, &fh) ||
                        (def_w > 0 && def_h > 0 && find_closest_size_fd(fd, chosen_fmt, def_w, def_h, &fw, &fh))) {
                    target_w = fw;
                    target_h = fh;
                }
            }
        } else {
            bool exact_found = false;
            bool any_no_info = false;
            uint32_t no_info_fmt = 0;
            for (size_t i = 0; i < matched_count; ++i) {
                size_match_t m = check_size_support_fd(fd, matched_fmts[i], req_width, req_height);
                if (m == SIZE_MATCH_EXACT) {
                    chosen_fmt = matched_fmts[i];
                    target_w = req_width;
                    target_h = req_height;
                    exact_found = true;
                    break;
                }
                if (m == SIZE_MATCH_NO_INFO && !any_no_info) {
                    any_no_info = true;
                    no_info_fmt = matched_fmts[i];
                }
            }
            if (!exact_found) {
                if (nearest) {
                    bool best_found = false;
                    uint64_t best_score = UINT64_MAX;
                    uint32_t best_fmt = matched_fmts[0];
                    uint32_t best_w = req_width;
                    uint32_t best_h = req_height;
                    for (size_t i = 0; i < matched_count; ++i) {
                        uint32_t cw = 0;
                        uint32_t ch = 0;
                        if (find_closest_size_fd(fd, matched_fmts[i], req_width, req_height, &cw, &ch)) {
                            uint64_t sc = score_size(cw, ch, req_width, req_height);
                            if (!best_found || sc < best_score) {
                                best_found = true;
                                best_score = sc;
                                best_fmt = matched_fmts[i];
                                best_w = cw;
                                best_h = ch;
                            }
                        }
                    }
                    chosen_fmt = best_fmt;
                    target_w = best_w;
                    target_h = best_h;
                } else if (any_no_info) {
                    chosen_fmt = no_info_fmt;
                } else {
                    camera_err_set(err, CAM_ERR_UNSUPPORTED,
                                   "size %ux%u is not supported for requested format(s)",
                                   (unsigned)req_width, (unsigned)req_height);
                    return false;
                }
            }
        }
    } else if (req_width == 0 && req_height == 0) {
        target_w = cur.fmt.pix.width;
        target_h = cur.fmt.pix.height;
    } else if (nearest) {
        uint32_t cw = 0;
        uint32_t ch = 0;
        if (find_closest_size_fd(fd, chosen_fmt, req_width, req_height, &cw, &ch)) {
            target_w = cw;
            target_h = ch;
        }
    }

    *out_fourcc = chosen_fmt;
    *out_width = target_w;
    *out_height = target_h;
    return true;
}

static void probe_fps_for_size(int fd, uint32_t pixel_format, camera_probe_size_t *sz)
{
    sz->fps_count = 0;
    for (uint32_t k = 0; sz->fps_count < CAMERA_MAX_PROBE_FPS; ++k) {
        struct v4l2_frmivalenum fival = {
            .index = k,
            .pixel_format = pixel_format,
            .width = sz->width,
            .height = sz->height,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fival) != 0) {
            break;
        }
        if (fival.type != V4L2_FRMIVAL_TYPE_DISCRETE) {
            break;
        }
        if (fival.discrete.numerator == 0) {
            continue;
        }
        sz->fps[sz->fps_count++] = (double)fival.discrete.denominator / (double)fival.discrete.numerator;
    }
}

bool camera_probe_device(const char *dev_path, camera_probe_result_t **out_result, camera_err_t *err)
{
    *out_result = NULL;
    if (!camera_path_acquire(dev_path, err)) {
        return false;
    }

    int fd = camera_v4l2_open_fd(dev_path, err);
    if (fd < 0) {
        camera_path_release(dev_path);
        return false;
    }

    camera_probe_result_t *res = calloc(1, sizeof(*res));
    if (res == NULL) {
        camera_v4l2_close_fd(fd);
        camera_path_release(dev_path);
        camera_err_set(err, CAM_ERR_NO_MEM, "out of memory allocating probe result");
        return false;
    }

    for (uint32_t i = 0; res->format_count < CAMERA_MAX_PROBE_FORMATS; ++i) {
        struct v4l2_fmtdesc desc = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .index = i,
        };
        if (CAM_IOCTL(fd, VIDIOC_ENUM_FMT, &desc) != 0) {
            int saved = errno;
            if (!is_enum_end_errno(saved)) {
                ESP_LOGW(TAG, "VIDIOC_ENUM_FMT(%u) failed (errno=%d)", (unsigned)i, saved);
            }
            break;
        }
        camera_probe_format_t *pf = &res->formats[res->format_count++];
        pf->pixel_format = desc.pixelformat;
        camera_fourcc_to_str(desc.pixelformat, pf->format);
        strlcpy(pf->description, (const char *)desc.description, sizeof(pf->description));
        pf->compressed = (desc.flags & V4L2_FMT_FLAG_COMPRESSED) != 0;
        pf->emulated = (desc.flags & V4L2_FMT_FLAG_EMULATED) != 0;

        for (uint32_t j = 0; pf->size_count < CAMERA_MAX_PROBE_SIZES; ++j) {
            struct v4l2_frmsizeenum fsz = {
                .index = j,
                .pixel_format = desc.pixelformat,
            };
            if (CAM_IOCTL(fd, VIDIOC_ENUM_FRAMESIZES, &fsz) != 0) {
                break;
            }
            if (fsz.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                camera_probe_size_t *sz = &pf->sizes[pf->size_count++];
                sz->width = fsz.discrete.width;
                sz->height = fsz.discrete.height;
                probe_fps_for_size(fd, desc.pixelformat, sz);
            } else if (fsz.type == V4L2_FRMSIZE_TYPE_STEPWISE || fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS) {
                pf->has_range = true;
                pf->min_width = fsz.stepwise.min_width;
                pf->max_width = fsz.stepwise.max_width;
                pf->step_width = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_width;
                pf->min_height = fsz.stepwise.min_height;
                pf->max_height = fsz.stepwise.max_height;
                pf->step_height = fsz.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? 1 : fsz.stepwise.step_height;
                break;
            } else {
                break;
            }
        }
    }

    camera_v4l2_query_controls(fd, res->controls, CAMERA_MAX_CONTROLS, &res->control_count);
    camera_v4l2_close_fd(fd);
    camera_path_release(dev_path);
    *out_result = res;
    return true;
}

void camera_probe_free(camera_probe_result_t *result)
{
    free(result);
}
