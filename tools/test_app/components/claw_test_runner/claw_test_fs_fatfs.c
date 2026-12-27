/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_fs.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

#define CLAW_TEST_FS_BASE_PATH       "/test"
#define CLAW_TEST_FS_PARTITION_LABEL "storage"
#define CLAW_TEST_FS_MAX_FILES       16
#define CLAW_TEST_FS_ALLOCATION_UNIT 4096

esp_err_t claw_test_fs_mount(const char **root)
{
    static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = CLAW_TEST_FS_MAX_FILES,
        .allocation_unit_size = CLAW_TEST_FS_ALLOCATION_UNIT,
    };
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(CLAW_TEST_FS_BASE_PATH, CLAW_TEST_FS_PARTITION_LABEL, &mount_config, &s_wl_handle);
    if (err == ESP_OK) {
        *root = CLAW_TEST_FS_BASE_PATH;
    }
    return err;
}

esp_err_t claw_test_fs_format(void)
{
    return esp_vfs_fat_spiflash_format_rw_wl(CLAW_TEST_FS_BASE_PATH, CLAW_TEST_FS_PARTITION_LABEL);
}
