/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "claw_test_fs.h"

#define CLAW_TEST_FS_TMPDIR_ENV  "TMPDIR"
#define CLAW_TEST_FS_DEFAULT_TMP "/tmp"
#define CLAW_TEST_FS_DIR_MODE    0755
#define CLAW_TEST_FS_ELF_SUFFIX  ".elf"
// claw_paths stores roots in 32-byte slots, so "/tmp/" + prefix + project must stay below that.
#define CLAW_TEST_FS_ROOT_PREFIX "claw_"

// FreeRTOS linux port hands task stacks to pthreads; ASan's own signal stack teardown misreports them.
const char *__asan_default_options(void)
{
    return "use_sigaltstack=0";
}

const char *__ubsan_default_options(void)
{
    return "halt_on_error=1:print_stacktrace=1";
}

esp_err_t claw_test_fs_mount(const char **root)
{
    // A short, per-app root keeps path lengths close to device mount points and is reused across runs.
    static char s_root[PATH_MAX];
    const char *tmp = getenv(CLAW_TEST_FS_TMPDIR_ENV);
    const char *name = program_invocation_short_name;
    size_t name_len = strlen(name), suffix_len = strlen(CLAW_TEST_FS_ELF_SUFFIX);
    if (name_len > suffix_len && !strcmp(name + name_len - suffix_len, CLAW_TEST_FS_ELF_SUFFIX)) {
        name_len -= suffix_len;
    }
    int written = snprintf(s_root, sizeof(s_root), "%s/" CLAW_TEST_FS_ROOT_PREFIX "%.*s", tmp && tmp[0] ? tmp : CLAW_TEST_FS_DEFAULT_TMP,
                           (int)name_len, name);
    if (written < 0 || (size_t)written >= sizeof(s_root)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (mkdir(s_root, CLAW_TEST_FS_DIR_MODE) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    *root = s_root;
    return ESP_OK;
}

esp_err_t claw_test_fs_format(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}
