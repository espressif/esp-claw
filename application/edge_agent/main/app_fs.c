/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_fs.h"

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ramfs.h"
#include "wear_levelling.h"
#include "esp_vfs_fat.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_check.h"
#include "nvs.h"
#include "claw_paths.h"
#include "esp_board_manager.h"
#include "esp_board_manager_includes.h"

#define APP_FS_SYSTEM_PARTITION_LABEL   "system"
#define APP_FS_STORAGE_PARTITION_LABEL  "storage"
#define APP_FS_SDCARD_DEVICE_NAME       "fs_sdcard"
#define APP_FS_NVS_NAMESPACE            "app_fs"
#define APP_FS_NVS_FORMAT_KEY           "format_req"

#define APP_FS_RAMFS_MAX_FILES          (8)
#define APP_FS_RAMFS_MAX_BYTES          (512 * 1024)
/* Leave one handle for copy_file() within the system FATFS max_files=8 budget. */
#define APP_FS_RECOVERY_MAX_DEPTH       (6)
#define APP_FS_RECOVERY_PATH_MAX        (256)

static const char *TAG = "app_fs";

static const char *const s_system_base_path = "/system";
static const char *const s_flash_storage_base_path = "/fatfs";
static const char *const s_ramfs_base_path = "/ramfs";
static const char *const s_recovery_dir_name = ".recovery";

static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static const claw_board_storage_handle_t *s_board_storage = NULL;

static const claw_board_storage_handle_t *storage_board_handle(void)
{
    if (!esp_board_manager_check_name(CLAW_BOARD_STORAGE_DEVICE_NAME)) {
        return NULL;
    }

    claw_board_storage_handle_t *handle = NULL;
    esp_err_t err = esp_board_device_get_handle(CLAW_BOARD_STORAGE_DEVICE_NAME, (void **)&handle);
    if (err != ESP_OK || handle == NULL) {
        ESP_LOGW(TAG, "Board storage device handle unavailable (%s)", esp_err_to_name(err));
        return NULL;
    }
    return handle;
}

// Active mount point of the writable storage: the flash fatfs partition by
// default, or the SD card's own mount point (taken from the device handle)
// when an SD card is in use. Exposed through app_fs_storage_base_path().
static char s_storage_base_path[32] = "/fatfs";

// Dot-prefixed by convention so storage list_dir hides the seed tree from the LLM.
static esp_err_t build_recovery_path(char *path, size_t path_size)
{
    int len = snprintf(path, path_size, "%s/%s", s_system_base_path, s_recovery_dir_name);
    ESP_RETURN_ON_FALSE(len > 0 && len < (int)path_size, ESP_ERR_INVALID_SIZE, TAG, "Recovery path too long");
    return ESP_OK;
}

static void log_fatfs_info(const char *base_path)
{
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    esp_err_t err = esp_vfs_fat_info(base_path, &total, &free_bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to query FATFS info for %s: %s", base_path, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "FATFS at %s total=%u used=%u",
                 base_path,
                 (unsigned int)total,
                 (unsigned int)(total - free_bytes));
    }
}

static esp_err_t copy_file(const char *src_path, const char *dst_path)
{
    esp_err_t ret = ESP_OK;
    char buf[512];
    size_t n;
    FILE *dst = NULL;
    FILE *src = fopen(src_path, "rb");
    ESP_RETURN_ON_FALSE(src, ESP_FAIL, TAG, "open src failed: %s (%s)", src_path, strerror(errno));

    dst = fopen(dst_path, "wb");
    ESP_GOTO_ON_FALSE(dst, ESP_FAIL, cleanup, TAG, "open dst failed: %s (%s)", dst_path, strerror(errno));

    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        ESP_GOTO_ON_FALSE(fwrite(buf, 1, n, dst) == n, ESP_FAIL, cleanup, TAG,
                          "write failed: %s (%s)", dst_path, strerror(errno));
    }

cleanup:
    if (dst) {
        if (fclose(dst) != 0 && ret == ESP_OK) {
            ret = ESP_FAIL;
        }
        if (ret != ESP_OK) {
            (void)unlink(dst_path);
        }
    }
    fclose(src);
    return ret;
}

// Restore files from src_dir (e.g. /system/.recovery) into dst_dir (the fatfs
// partition), copying only entries that are missing in dst_dir. Existing files
// are left untouched regardless of whether their content is intact - this both
// re-seeds a freshly formatted partition and patches up partial data loss.
// Missing source dir is not an error; there is simply nothing to recover.
static esp_err_t recover_missing_files(const char *src_dir, const char *dst_dir, unsigned depth)
{
    if (depth > APP_FS_RECOVERY_MAX_DEPTH) {
        ESP_LOGW(TAG, "recovery max depth exceeded: %s", src_dir);
        return ESP_ERR_INVALID_SIZE;
    }
    DIR *dir = opendir(src_dir);
    if (!dir) {
        int err = errno;
        if (err == ENOENT) {
            if (depth == 0) {
                ESP_LOGI(TAG, "no recovery source at %s", src_dir);
            }
            return ESP_OK;
        }
        ESP_LOGW(TAG, "recovery source unavailable: %s (%s)", src_dir, strerror(err));
        return ESP_FAIL;
    }

    esp_err_t result = ESP_OK;
    char *src_path = malloc(APP_FS_RECOVERY_PATH_MAX);
    char *dst_path = malloc(APP_FS_RECOVERY_PATH_MAX);
    if (!src_path || !dst_path) {
        free(src_path);
        free(dst_path);
        closedir(dir);
        return ESP_ERR_NO_MEM;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (snprintf(src_path, APP_FS_RECOVERY_PATH_MAX, "%s/%s", src_dir, entry->d_name) >= APP_FS_RECOVERY_PATH_MAX ||
                snprintf(dst_path, APP_FS_RECOVERY_PATH_MAX, "%s/%s", dst_dir, entry->d_name) >= APP_FS_RECOVERY_PATH_MAX) {
            ESP_LOGW(TAG, "path too long, skipping %s/%s", src_dir, entry->d_name);
            result = ESP_ERR_INVALID_SIZE;
            continue;
        }

        struct stat st;
        if (stat(src_path, &st) != 0) {
            ESP_LOGW(TAG, "stat failed: %s (%s)", src_path, strerror(errno));
            result = ESP_FAIL;
            continue;
        }

        struct stat dst_st;
        bool dst_exists = (stat(dst_path, &dst_st) == 0);

        if (S_ISDIR(st.st_mode)) {
            if (!dst_exists && mkdir(dst_path, 0777) != 0 && errno != EEXIST) {
                ESP_LOGE(TAG, "mkdir failed: %s (%s)", dst_path, strerror(errno));
                result = ESP_FAIL;
                continue;
            }
            // Recurse so files missing inside an existing directory are restored too.
            esp_err_t sub_err = recover_missing_files(src_path, dst_path, depth + 1);
            if (sub_err != ESP_OK) {
                result = sub_err;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (dst_exists) {
                continue;  // keep whatever is already there, even if corrupt
            }
            esp_err_t copy_err = copy_file(src_path, dst_path);
            if (copy_err != ESP_OK) {
                result = copy_err;
            } else {
                ESP_LOGW(TAG, "recovered %s -> %s", src_path, dst_path);
            }
        }
    }

    free(src_path);
    free(dst_path);
    closedir(dir);
    return result;
}

esp_err_t app_fs_request_storage_format(void *ctx)
{
    (void)ctx;
    nvs_handle_t nvs;
    ESP_RETURN_ON_ERROR(nvs_open(APP_FS_NVS_NAMESPACE, NVS_READWRITE, &nvs), TAG, "Failed to open format request");
    esp_err_t err = nvs_set_u8(nvs, APP_FS_NVS_FORMAT_KEY, 1);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    ESP_RETURN_ON_ERROR(err, TAG, "Failed to persist format request");
    ESP_LOGW(TAG, "DATA storage will be formatted on next boot");
    return ESP_OK;
}

static bool peek_storage_format_request(void)
{
    nvs_handle_t nvs;
    uint8_t requested = 0;
    if (nvs_open(APP_FS_NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_get_u8(nvs, APP_FS_NVS_FORMAT_KEY, &requested);
    nvs_close(nvs);
    return err == ESP_OK && requested != 0;
}

// Erase the format request only immediately before resetting/formatting a valid volume.
static bool consume_storage_format_request(void)
{
    nvs_handle_t nvs;
    if (nvs_open(APP_FS_NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_erase_key(nvs, APP_FS_NVS_FORMAT_KEY);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to consume format request, skipping format: %s", esp_err_to_name(err));
    }
    nvs_close(nvs);
    return err == ESP_OK;
}

#if defined(CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT)
// Return the SD card device that the board manager mounted, or NULL when there
// is no usable SD card. The mount point is taken from the device handle
// (board_devices.yaml decides where the card lives) rather than assumed.
// Hot-plug is out of scope, so the handle is sampled once at boot.
static dev_fs_fat_handle_t *storage_sdcard_handle(void)
{
    dev_fs_fat_handle_t *handle = NULL;
    esp_err_t err = esp_board_device_get_handle(APP_FS_SDCARD_DEVICE_NAME, (void **)&handle);
    if (err != ESP_OK || handle == NULL) {
        ESP_LOGI(TAG, "No SD card device, using flash fatfs");
        return NULL;
    }

    if (!handle->mount_point || !handle->mount_point[0] || handle->card == NULL) {
        ESP_LOGW(TAG, "SD card device present but not mounted, using flash fatfs");
        return NULL;
    }

    return handle;
}
#endif  /* CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT */

static esp_err_t app_fs_init_system(void)
{
    // The read-only mount gets its sector and cluster sizes from the image.
    esp_vfs_fat_mount_config_t mount_config = {
        .max_files = 8,
        .disk_status_check_enable = false,
    };

    esp_err_t err = esp_vfs_fat_spiflash_mount_ro(s_system_base_path,
                                                  APP_FS_SYSTEM_PARTITION_LABEL,
                                                  &mount_config);
    ESP_RETURN_ON_ERROR(err, TAG, "Failed to mount SYSTEM: %s", esp_err_to_name(err));

    log_fatfs_info(s_system_base_path);
    return ESP_OK;
}

static esp_err_t app_fs_init_storage(void)
{
    char recovery_path[64];
    ESP_RETURN_ON_ERROR(build_recovery_path(recovery_path, sizeof(recovery_path)), TAG, "Failed to build recovery path");
    bool format_requested = peek_storage_format_request();

    s_board_storage = NULL;

    // 1. Prefer board-managed external storage registered in Board Manager (e.g. onboard SPI NAND).
    const claw_board_storage_handle_t *board_storage = storage_board_handle();
    bool require_board = false;
#if CONFIG_APP_FS_REQUIRE_BOARD_STORAGE
    require_board = true;
#endif
    bool board_usable = board_storage && board_storage->mount_point && board_storage->mount_point[0];
    if (board_usable && strlen(board_storage->mount_point) >= sizeof(s_storage_base_path)) {
        ESP_LOGE(TAG, "Board storage mount path too long: %s", board_storage->mount_point);
        if (require_board) {
            if (board_storage->on_unavailable) {
                board_storage->on_unavailable(ESP_ERR_INVALID_SIZE, board_storage->on_unavailable_ctx);
            }
            return ESP_ERR_INVALID_SIZE;
        }
        board_usable = false;
    }
    if (!board_usable && require_board) {
        esp_err_t err = (board_storage && board_storage->init_error != ESP_OK)
                        ? board_storage->init_error : ESP_ERR_NOT_FOUND;
        ESP_LOGE(TAG, "Required board DATA storage unavailable: %s", esp_err_to_name(err));
        if (board_storage && board_storage->on_unavailable) {
            board_storage->on_unavailable(err, board_storage->on_unavailable_ctx);
        }
        return err;
    }
    if (board_usable) {
        if (format_requested) {
            if (board_storage->reset) {
                if (consume_storage_format_request()) {
                    ESP_LOGW(TAG, "Resetting board DATA storage as requested");
                    ESP_RETURN_ON_ERROR(board_storage->reset(board_storage->ctx), TAG,
                                        "Board storage reset failed");
                }
            } else {
                ESP_LOGW(TAG, "Board storage does not support DATA reset; clearing request");
                (void)consume_storage_format_request();
            }
        }
        strlcpy(s_storage_base_path, board_storage->mount_point, sizeof(s_storage_base_path));
        s_board_storage = board_storage;
        // Skip synchronous boot-time capacity traversal; callers query space on demand.
        ESP_LOGI(TAG, "Board storage mounted at %s", s_storage_base_path);
        esp_err_t rec = recover_missing_files(recovery_path, s_storage_base_path, 0);
        if (rec != ESP_OK) {
            ESP_LOGW(TAG, "Recovery into board storage incomplete: %s", esp_err_to_name(rec));
        }
        return ESP_OK;
    }

#if defined(CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT)
    // 1. Prefer an SD card that the board manager already mounted. The active
    //    storage path becomes the card's own mount point (from the handle), so
    //    the rest of the app follows it via app_fs_storage_base_path(). The
    //    flash fatfs partition is left unmounted in this case. Only available
    //    when the board manager was built with fs_fat (SD card) support.
    dev_fs_fat_handle_t *sdcard = storage_sdcard_handle();
    if (sdcard) {
        strlcpy(s_storage_base_path, sdcard->mount_point, sizeof(s_storage_base_path));
        ESP_LOGI(TAG, "Using SD card at '%s' as fatfs storage", s_storage_base_path);
        if (format_requested && consume_storage_format_request()) {
            ESP_LOGW(TAG, "Formatting SD card storage as requested");
            esp_err_t fmt = esp_vfs_fat_sdcard_format(s_storage_base_path, sdcard->card);
            ESP_RETURN_ON_ERROR(fmt, TAG, "SD card format failed: %s", esp_err_to_name(fmt));
        }
        esp_err_t rec = recover_missing_files(recovery_path, s_storage_base_path, 0);
        if (rec != ESP_OK) {
            ESP_LOGW(TAG, "Recovery into SD card incomplete: %s", esp_err_to_name(rec));
        }
        log_fatfs_info(s_storage_base_path);
        return ESP_OK;
    }
#endif  /* CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT */

    // 2. No usable SD card: mount the flash partition without destroying
    //    existing data on a corrupt or incompatible filesystem.
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    strlcpy(s_storage_base_path, s_flash_storage_base_path, sizeof(s_storage_base_path));
    if (format_requested && consume_storage_format_request()) {
        // An explicit format request may also replace a filesystem that no longer mounts.
        esp_vfs_fat_mount_config_t format_config = mount_config;
        format_config.format_if_mount_failed = true;
        ESP_LOGW(TAG, "Formatting flash storage as requested");
        esp_err_t fmt = esp_vfs_fat_spiflash_format_cfg_rw_wl(s_flash_storage_base_path,
                                                              APP_FS_STORAGE_PARTITION_LABEL,
                                                              &format_config);
        ESP_RETURN_ON_ERROR(fmt, TAG, "Flash storage format failed: %s", esp_err_to_name(fmt));
    }
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(s_flash_storage_base_path,
                                                     APP_FS_STORAGE_PARTITION_LABEL,
                                                     &mount_config,
                                                     &s_wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flash fatfs mount failed: %s; DATA preserved, explicit recovery required",
                 esp_err_to_name(err));
        return err;
    }

    // 3. Restore any files present under /system/.recovery but missing from the
    //    fatfs partition (covers both a freshly formatted partition and partial
    //    data loss). Existing files are kept as-is.
    esp_err_t rec = recover_missing_files(recovery_path, s_storage_base_path, 0);
    if (rec != ESP_OK) {
        ESP_LOGW(TAG, "Recovery into flash fatfs incomplete: %s", esp_err_to_name(rec));
    }

    log_fatfs_info(s_storage_base_path);
    return ESP_OK;
}

const char *app_fs_storage_base_path(void)
{
    return s_storage_base_path;
}

const char *app_fs_system_base_path(void)
{
    return s_system_base_path;
}

const char *app_fs_ramfs_base_path(void)
{
#ifdef CONFIG_SPIRAM
    return s_ramfs_base_path;
#else
    return NULL;
#endif
}

esp_err_t app_fs_get_storage_space(void *ctx,
                                   uint64_t *total_bytes,
                                   uint64_t *free_bytes)
{
    (void)ctx;
    ESP_RETURN_ON_FALSE(total_bytes && free_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "space output is NULL");
    if (s_board_storage && s_board_storage->get_space) {
        return s_board_storage->get_space(s_board_storage->ctx, total_bytes, free_bytes);
    }
    return esp_vfs_fat_info(s_storage_base_path, total_bytes, free_bytes);
}

static esp_err_t app_fs_init_ramfs(void)
{
    ramfs_config_t config = {
        .base_path = s_ramfs_base_path,
        .max_files = APP_FS_RAMFS_MAX_FILES,
        .max_bytes = APP_FS_RAMFS_MAX_BYTES,
        .caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
    };
    ESP_RETURN_ON_ERROR(ramfs_register(&config), TAG,
                        "Failed to mount RAMFS at %s", s_ramfs_base_path);

    ESP_LOGI(TAG, "RAMFS mounted at %s max_files=%u max_bytes=%u",
             s_ramfs_base_path,
             (unsigned int)APP_FS_RAMFS_MAX_FILES,
             (unsigned int)APP_FS_RAMFS_MAX_BYTES);

    return ESP_OK;
}

esp_err_t app_fs_init(void)
{
    ESP_RETURN_ON_ERROR(app_fs_init_system(), TAG, "Failed to mount SYSTEM");
    ESP_RETURN_ON_ERROR(app_fs_init_storage(), TAG, "Failed to mount DATA");
#ifdef CONFIG_SPIRAM
    ESP_RETURN_ON_ERROR(app_fs_init_ramfs(), TAG, "Failed to mount RAMFS");
#endif
    return ESP_OK;
}
