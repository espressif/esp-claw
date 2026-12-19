/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <sys/time.h>
#include "linux/videodev2.h"

#ifndef VIDIOC_S_DQBUF_TIMEOUT
#define VIDIOC_S_DQBUF_TIMEOUT  _IOWR('V', BASE_VIDIOC_PRIVATE + 6, struct timeval)
#endif

#ifndef VIDIOC_G_DQBUF_TIMEOUT
#define VIDIOC_G_DQBUF_TIMEOUT  _IOWR('V', BASE_VIDIOC_PRIVATE + 7, struct timeval)
#endif
