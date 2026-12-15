/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"
#include "claw_paths.h"

#if LV_USE_TINY_TTF

static const char *TAG = "lua_lvgl_font";

/* LVGL 9 cannot unregister an fs driver, so one driver outlives every lvgl state. */
static lv_fs_drv_t s_fs_drv;
static bool s_fs_registered;

static bool lua_lvgl_path_has_parent_ref(const char *path)
{
    const char *p = path;

    while (p && *p) {
        if ((p[0] == '.' && p[1] == '.' && (p[2] == '\0' || p[2] == '/' || p[2] == '\\')) ||
                ((p[0] == '/' || p[0] == '\\') && p[1] == '.' && p[2] == '.' &&
                 (p[3] == '\0' || p[3] == '/' || p[3] == '\\'))) {
            return true;
        }
        p++;
    }
    return false;
}

static const char *lua_lvgl_skip_drive_prefix(const char *path)
{
    if (!path) {
        return NULL;
    }
    if (path[0] == LUA_MODULE_LVGL_FS_LETTER && path[1] == ':') {
        path += 2;
    }
    while (*path == '/' || *path == '\\') {
        path++;
    }
    return path;
}

static bool lua_lvgl_path_starts_with_data_root(const lua_lvgl_state_t *lv, const char *path, const char **out_rel)
{
    size_t root_len;

    if (!path || !lv->data_root[0]) {
        return false;
    }
    root_len = strlen(lv->data_root);
    if (strncmp(path, lv->data_root, root_len) != 0) {
        return false;
    }
    if (path[root_len] == '\0') {
        *out_rel = "";
        return true;
    }
    if (path[root_len] == '/' || path[root_len] == '\\') {
        *out_rel = path + root_len + 1;
        return true;
    }
    return false;
}

static esp_err_t lua_lvgl_normalize_font_path(const lua_lvgl_state_t *lv, const char *path, char *out, size_t out_size)
{
    const char *rel = NULL;
    int written;

    ESP_RETURN_ON_FALSE(path && path[0], ESP_ERR_INVALID_ARG, TAG, "font path is empty");
    ESP_RETURN_ON_FALSE(out && out_size > 0, ESP_ERR_INVALID_ARG, TAG, "path output missing");

    if (path[0] == LUA_MODULE_LVGL_FS_LETTER && path[1] == ':') {
        rel = lua_lvgl_skip_drive_prefix(path);
    } else if (lua_lvgl_path_starts_with_data_root(lv, path, &rel)) {
        rel = lua_lvgl_skip_drive_prefix(rel);
    } else if (path[0] == '/' || path[0] == '\\') {
        return ESP_ERR_INVALID_ARG;
    } else {
        rel = lua_lvgl_skip_drive_prefix(path);
    }

    ESP_RETURN_ON_FALSE(rel && rel[0], ESP_ERR_INVALID_ARG, TAG, "font path points to data root");
    ESP_RETURN_ON_FALSE(!lua_lvgl_path_has_parent_ref(rel), ESP_ERR_INVALID_ARG, TAG, "font path escapes data root");

    written = snprintf(out, out_size, "%s", rel);
    ESP_RETURN_ON_FALSE(written > 0 && (size_t)written < out_size, ESP_ERR_INVALID_SIZE, TAG, "font path too long");
    return ESP_OK;
}

static esp_err_t lua_lvgl_to_vfs_path(const lua_lvgl_state_t *lv, const char *path, char *out, size_t out_size)
{
    const char *rel = lua_lvgl_skip_drive_prefix(path);
    int written;

    ESP_RETURN_ON_FALSE(lv->data_root[0], ESP_ERR_INVALID_STATE, TAG, "data root is not configured");
    ESP_RETURN_ON_FALSE(rel && rel[0], ESP_ERR_INVALID_ARG, TAG, "fs path is empty");
    ESP_RETURN_ON_FALSE(!lua_lvgl_path_has_parent_ref(rel), ESP_ERR_INVALID_ARG, TAG, "fs path escapes data root");

    written = snprintf(out, out_size, "%s/%s", lv->data_root, rel);
    ESP_RETURN_ON_FALSE(written > 0 && (size_t)written < out_size, ESP_ERR_INVALID_SIZE, TAG, "vfs path too long");
    return ESP_OK;
}

static esp_err_t lua_lvgl_to_root_vfs_path(claw_path_root_t root, const char *path, char *out, size_t out_size)
{
    const char *rel = lua_lvgl_skip_drive_prefix(path);

    ESP_RETURN_ON_FALSE(rel && rel[0], ESP_ERR_INVALID_ARG, TAG, "font fs path is empty");
    ESP_RETURN_ON_FALSE(!lua_lvgl_path_has_parent_ref(rel), ESP_ERR_INVALID_ARG, TAG, "font fs path escapes root");
    return claw_paths_join(root, rel, out, out_size);
}

static esp_err_t lua_lvgl_read_font_file(const char *vfs_path, uint8_t **out_data, size_t *out_size)
{
    FILE *fp;
    long file_size;
    uint8_t *data;
    size_t read_len;

    ESP_RETURN_ON_FALSE(vfs_path && out_data && out_size, ESP_ERR_INVALID_ARG, TAG, "font read argument missing");
    fp = fopen(vfs_path, "rb");
    if (!fp) {
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return ESP_FAIL;
    }
    file_size = ftell(fp);
    if (file_size <= 0) {
        fclose(fp);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return ESP_FAIL;
    }

    data = (uint8_t *)heap_caps_malloc((size_t)file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        data = (uint8_t *)heap_caps_malloc((size_t)file_size, MALLOC_CAP_8BIT);
    }
    if (!data) {
        fclose(fp);
        ESP_LOGW(TAG, "font allocation failed: %ld bytes", file_size);
        return ESP_ERR_NO_MEM;
    }

    read_len = fread(data, 1, (size_t)file_size, fp);
    fclose(fp);
    if (read_len != (size_t)file_size) {
        free(data);
        return ESP_FAIL;
    }

    *out_data = data;
    *out_size = (size_t)file_size;
    return ESP_OK;
}

static esp_err_t lua_lvgl_read_font_data(const char *font_path, uint8_t **out_data, size_t *out_size)
{
    char vfs_path[LUA_MODULE_LVGL_PATH_MAX] = {0};
    esp_err_t system_ret;

    ESP_RETURN_ON_FALSE(out_data && out_size, ESP_ERR_INVALID_ARG, TAG, "font output missing");
    *out_data = NULL;
    *out_size = 0;

    ESP_RETURN_ON_ERROR(lua_lvgl_to_root_vfs_path(CLAW_PATH_SYSTEM, font_path, vfs_path, sizeof(vfs_path)), TAG, "resolve font system path failed");
    system_ret = lua_lvgl_read_font_file(vfs_path, out_data, out_size);
    if (system_ret != ESP_ERR_NOT_FOUND) {
        return system_ret;
    }

    ESP_RETURN_ON_ERROR(lua_lvgl_to_root_vfs_path(CLAW_PATH_DATA, font_path, vfs_path, sizeof(vfs_path)), TAG, "resolve font data path failed");
    return lua_lvgl_read_font_file(vfs_path, out_data, out_size);
}

static bool lua_lvgl_fs_ready_cb(lv_fs_drv_t *drv)
{
    const lua_lvgl_state_t *lv = drv->user_data;
    return lv && lv->data_root[0] != '\0';
}

static void *lua_lvgl_fs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    char vfs_path[LUA_MODULE_LVGL_PATH_MAX];
    const char *flags = NULL;
    const lua_lvgl_state_t *lv = drv->user_data;

    if (!lv || lua_lvgl_to_vfs_path(lv, path, vfs_path, sizeof(vfs_path)) != ESP_OK) {
        return NULL;
    }
    if (mode == LV_FS_MODE_RD) {
        flags = "rb";
    } else if (mode == LV_FS_MODE_WR) {
        flags = "wb";
    } else if (mode == (LV_FS_MODE_RD | LV_FS_MODE_WR)) {
        flags = "rb+";
    } else {
        return NULL;
    }
    return fopen(vfs_path, flags);
}

static lv_fs_res_t lua_lvgl_fs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
    (void)drv;
    return fclose((FILE *)file_p) == 0 ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t lua_lvgl_fs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    size_t read_len;

    (void)drv;
    read_len = fread(buf, 1, btr, (FILE *)file_p);
    if (br) {
        *br = (uint32_t)read_len;
    }
    if (read_len < btr && ferror((FILE *)file_p)) {
        return LV_FS_RES_FS_ERR;
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t lua_lvgl_fs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    int origin;

    (void)drv;
    switch (whence) {
    case LV_FS_SEEK_SET:
        origin = SEEK_SET;
        break;
    case LV_FS_SEEK_CUR:
        origin = SEEK_CUR;
        break;
    case LV_FS_SEEK_END:
        origin = SEEK_END;
        break;
    default:
        return LV_FS_RES_INV_PARAM;
    }
    return fseek((FILE *)file_p, (long)pos, origin) == 0 ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t lua_lvgl_fs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
    long pos;

    (void)drv;
    pos = ftell((FILE *)file_p);
    if (pos < 0) {
        return LV_FS_RES_FS_ERR;
    }
    if (pos_p) {
        *pos_p = (uint32_t)pos;
    }
    return LV_FS_RES_OK;
}

esp_err_t lua_lvgl_set_data_root(lua_lvgl_state_t *lv, const char *data_root)
{
    ESP_RETURN_ON_FALSE(data_root && data_root[0], ESP_ERR_INVALID_ARG, TAG, "data root is required");
    size_t len = strlen(data_root);

    while (len > 1 && data_root[len - 1] == '/') {
        len--;
    }
    ESP_RETURN_ON_FALSE(len < sizeof(lv->data_root), ESP_ERR_INVALID_SIZE, TAG, "data root too long");
    memcpy(lv->data_root, data_root, len);
    lv->data_root[len] = '\0';
    return ESP_OK;
}

esp_err_t lua_lvgl_register_fs_locked(lua_lvgl_state_t *lv)
{
    if (!s_fs_registered) {
        ESP_RETURN_ON_FALSE(lv_fs_get_drv(LUA_MODULE_LVGL_FS_LETTER) == NULL, ESP_ERR_INVALID_STATE, TAG,
                            "LVGL fs letter already in use");
        lv_fs_drv_init(&s_fs_drv);
        s_fs_drv.letter = LUA_MODULE_LVGL_FS_LETTER;
        s_fs_drv.ready_cb = lua_lvgl_fs_ready_cb;
        s_fs_drv.open_cb = lua_lvgl_fs_open_cb;
        s_fs_drv.close_cb = lua_lvgl_fs_close_cb;
        s_fs_drv.read_cb = lua_lvgl_fs_read_cb;
        s_fs_drv.seek_cb = lua_lvgl_fs_seek_cb;
        s_fs_drv.tell_cb = lua_lvgl_fs_tell_cb;
        lv_fs_drv_register(&s_fs_drv);
        s_fs_registered = true;
    }
    s_fs_drv.user_data = lv;
    return ESP_OK;
}

void lua_lvgl_release_fs_locked(lua_lvgl_state_t *lv)
{
    if (s_fs_drv.user_data == lv) {
        s_fs_drv.user_data = NULL;
    }
}

static void font_record_ref(lua_lvgl_font_record_t *record)
{
    if (record) {
        atomic_fetch_add(&record->refs, 1);
    }
}

static void font_record_unref(lua_lvgl_font_record_t *record)
{
    if (record && atomic_fetch_sub(&record->refs, 1) == 1) {
        free(record);
    }
}

lua_lvgl_font_ud_t *lua_lvgl_check_font(lua_State *L, int index)
{
    return (lua_lvgl_font_ud_t *)luaL_checkudata(L, index, LUA_LVGL_FONT_MT);
}

lv_font_t *lua_lvgl_validate_font_locked(lua_lvgl_state_t *lv, const lua_lvgl_font_ud_t *ud, const char **out_error)
{
    lua_lvgl_font_record_t *record = ud ? ud->record : NULL;

    if (!lv->runtime_initialized) {
        *out_error = "lvgl runtime is not initialized";
        return NULL;
    }
    if (!record || record->generation != lv->generation) {
        *out_error = "lvgl font belongs to an old runtime";
        return NULL;
    }
    if (!record->valid || !record->font) {
        *out_error = "lvgl font has been deleted";
        return NULL;
    }
    return record->font;
}

static void lua_lvgl_refresh_default_font_screens_locked(lua_lvgl_state_t *lv);

static lua_lvgl_font_data_t *find_cached_font_data_locked(lua_lvgl_state_t *lv, const char *path)
{
    for (lua_lvgl_font_record_t *record = lv->fonts; record; record = record->next) {
        if (record->valid && record->data && record->generation == lv->generation &&
                strcmp(record->data->path, path) == 0) {
            return record->data;
        }
    }
    return NULL;
}

static esp_err_t read_font_data_unlocked(const char *path, lua_lvgl_font_data_t **out_data)
{
    lua_lvgl_font_data_t *data = (lua_lvgl_font_data_t *)calloc(1, sizeof(*data));
    esp_err_t err;

    ESP_RETURN_ON_FALSE(data, ESP_ERR_NO_MEM, TAG, "font data allocation failed");
    data->path = strdup(path);
    if (!data->path) {
        free(data);
        return ESP_ERR_NO_MEM;
    }
    err = lua_lvgl_read_font_data(path, &data->bytes, &data->size);
    if (err != ESP_OK) {
        free(data->path);
        free(data);
        return err;
    }
    data->refs = 1;
    *out_data = data;
    return ESP_OK;
}

static void lua_lvgl_release_font_data(lua_lvgl_font_data_t *data)
{
    if (!data || --data->refs > 0) {
        return;
    }
    free(data->bytes);
    free(data->path);
    free(data);
}

static void detach_fallback_locked(lua_lvgl_font_record_t *record)
{
    if (record->font) {
        record->font->fallback = NULL;
    }
    if (record->fallback_record) {
        lua_lvgl_font_record_t *old_fb = record->fallback_record;
        record->fallback_record = NULL;
        font_record_unref(old_fb);
    }
}

static void lua_lvgl_release_font_record(lua_lvgl_state_t *lv, lua_lvgl_font_record_t *record)
{
    if (!record || !record->valid) {
        return;
    }
    if (lv->default_font == record) {
        lv->default_font = NULL;
        lua_lvgl_refresh_default_font_screens_locked(lv);
    }
    /* Detach any font referencing this record as a fallback before destroying lv_font_t. */
    for (lua_lvgl_font_record_t *other = lv->fonts; other; other = other->next) {
        if (other->fallback_record == record) {
            detach_fallback_locked(other);
        }
    }
    detach_fallback_locked(record);
    if (record->font) {
        lv_tiny_ttf_destroy(record->font);
        record->font = NULL;
    }
    lua_lvgl_release_font_data(record->data);
    record->data = NULL;
    record->valid = false;
}

static lua_lvgl_font_record_t *lua_lvgl_unlink_font_record_locked(lua_lvgl_state_t *lv, lua_lvgl_font_record_t *target)
{
    lua_lvgl_font_record_t **cursor = &lv->fonts;

    while (*cursor) {
        lua_lvgl_font_record_t *record = *cursor;
        if (record == target) {
            *cursor = record->next;
            record->next = NULL;
            return record;
        }
        cursor = &record->next;
    }
    return NULL;
}

void lua_lvgl_release_fonts_locked(lua_lvgl_state_t *lv)
{
    lua_lvgl_font_record_t **cursor = &lv->fonts;

    while (*cursor) {
        lua_lvgl_font_record_t *record = *cursor;
        if (record->generation == lv->generation) {
            *cursor = record->next;
            record->next = NULL;
            lua_lvgl_release_font_record(lv, record);
            font_record_unref(record);
        } else {
            cursor = &record->next;
        }
    }
}

void lua_lvgl_apply_default_font_locked(lua_lvgl_state_t *lv, lv_obj_t *obj)
{
    if (obj && lv->default_font && lv->default_font->valid && lv->default_font->font) {
        lv_obj_set_style_text_font(obj, lv->default_font->font, 0);
    }
}

static void lua_lvgl_refresh_default_font_screens_locked(lua_lvgl_state_t *lv)
{
    if (lv->root_screen && lv_obj_is_valid(lv->root_screen)) {
        if (lv->default_font) {
            lua_lvgl_apply_default_font_locked(lv, lv->root_screen);
        } else {
            lv_obj_set_style_text_font(lv->root_screen, LV_FONT_DEFAULT, 0);
        }
    }
    for (lua_lvgl_obj_record_t *record = lv->records; record; record = record->next) {
        if (record->type == LUA_LVGL_OBJ_SCREEN && record->valid && record->obj &&
                record->obj != lv->root_screen) {
            if (lv->default_font) {
                lua_lvgl_apply_default_font_locked(lv, record->obj);
            } else {
                lv_obj_set_style_text_font(record->obj, LV_FONT_DEFAULT, 0);
            }
        }
    }
}

static int lua_lvgl_font_load(lua_State *L)
{
    const char *path = LUA_MODULE_LVGL_DEFAULT_FONT_PATH;
    int size = 16;
    int cache_size = LV_TINY_TTF_CACHE_GLYPH_CNT;
    int opts_index = 0;
    char normalized_path[LUA_MODULE_LVGL_PATH_MAX];
    lua_lvgl_font_data_t *font_data = NULL;
    lv_font_t *font;
    lua_lvgl_font_record_t *record;
    lua_lvgl_font_ud_t *ud;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err;
    static const char *const font_fields[] = {"size", "cache_size", NULL};

    if (lua_type(L, 1) == LUA_TSTRING) {
        path = lua_tostring(L, 1);
        opts_index = 2;
    } else if (lua_istable(L, 1)) {
        opts_index = 1;
    } else if (!lua_isnoneornil(L, 1)) {
        return luaL_argerror(L, 1, "font path must be a string or options table");
    } else {
        opts_index = 2;
    }

    lua_lvgl_check_opt_fields(L, opts_index, "font", LUA_LVGL_OPT_FIELDS(font_fields));
    if (lua_lvgl_opt_table(L, opts_index)) {
        size = lua_lvgl_get_opt_int_field(L, opts_index, "size", size);
        cache_size = lua_lvgl_get_opt_int_field(L, opts_index, "cache_size", cache_size);
    }
    luaL_argcheck(L, size > 0, opts_index, "font size must be positive");
    luaL_argcheck(L, cache_size >= 0, opts_index, "cache_size must be non-negative");

    err = lua_lvgl_normalize_font_path(lv, path, normalized_path, sizeof(normalized_path));
    if (err != ESP_OK) {
        if (err == ESP_ERR_INVALID_ARG) {
            return luaL_error(L, "font path must be relative or under DATA root %s", lv->data_root);
        }
        return lua_lvgl_error_esp(L, "font path", err);
    }

    /* Pre-allocate userdata outside the LVGL lock. */
    ud = (lua_lvgl_font_ud_t *)lua_newuserdata(L, sizeof(*ud));
    ud->record = NULL;
    luaL_getmetatable(L, LUA_LVGL_FONT_MT);
    lua_setmetatable(L, -2);

    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    font_data = find_cached_font_data_locked(lv, normalized_path);
    if (font_data) {
        font_data->refs++;
    } else {
        lua_lvgl_font_data_t *loaded = NULL;
        /* Release the display lock during TTF file I/O so screen refreshes do not stall. */
        lua_lvgl_unlock(L);
        err = read_font_data_unlocked(normalized_path, &loaded);
        if (err != ESP_OK) {
            return luaL_error(L, "failed to read font: %s (%s)", normalized_path, esp_err_to_name(err));
        }
        err = lua_lvgl_lock(L);
        if (err != ESP_OK) {
            lua_lvgl_release_font_data(loaded);
            return lua_lvgl_error_esp(L, "lock", err);
        }
        if (!lv->runtime_initialized) {
            lua_lvgl_release_font_data(loaded);
            lua_lvgl_unlock(L);
            return luaL_error(L, "lvgl runtime is not initialized");
        }
        font_data = find_cached_font_data_locked(lv, normalized_path);
        if (font_data) {
            font_data->refs++;
            lua_lvgl_release_font_data(loaded);
        } else {
            font_data = loaded;
        }
    }
    font = lv_tiny_ttf_create_data_ex(font_data->bytes, font_data->size, size, LV_FONT_KERNING_NORMAL, (size_t)cache_size);
    if (!font) {
        lua_lvgl_release_font_data(font_data);
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl failed to create font: %s", normalized_path);
    }
    record = (lua_lvgl_font_record_t *)calloc(1, sizeof(*record));
    if (!record) {
        lv_tiny_ttf_destroy(font);
        lua_lvgl_release_font_data(font_data);
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl font record allocation failed");
    }
    atomic_init(&record->refs, 2);
    record->state = lv;
    record->font = font;
    record->data = font_data;
    record->generation = lv->generation;
    record->valid = true;
    record->next = lv->fonts;
    lv->fonts = record;
    ud->record = record;
    lua_lvgl_unlock(L);
    return 1;
}

static int lua_lvgl_set_default_font(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_isnoneornil(L, 1) ? NULL : lua_lvgl_check_font(L, 1);
    const char *font_error = NULL;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_lock(L);

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    if (ud) {
        if (!lua_lvgl_validate_font_locked(lv, ud, &font_error)) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", font_error);
        }
        lv->default_font = ud->record;
    } else {
        lv->default_font = NULL;
    }
    lua_lvgl_refresh_default_font_screens_locked(lv);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_font_delete(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_lvgl_check_font(L, 1);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_lock(L);

    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (ud->record && ud->record->generation == lv->generation) {
        lua_lvgl_font_record_t *record = lua_lvgl_unlink_font_record_locked(lv, ud->record);
        if (record) {
            lua_lvgl_release_font_record(lv, record);
            font_record_unref(record);
        }
    }
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_font_set_size(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_lvgl_check_font(L, 1);
    int size = (int)luaL_checkinteger(L, 2);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err;
    lv_font_t *font;
    const char *font_error = NULL;

    luaL_argcheck(L, size > 0, 2, "font size must be positive");
    err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    font = lua_lvgl_validate_font_locked(lv, ud, &font_error);
    if (!font) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", font_error);
    }
    lv_tiny_ttf_set_size(font, size);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_font_set_fallback(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_lvgl_check_font(L, 1);
    bool use_builtin = false;
    lua_lvgl_font_ud_t *fb_ud = NULL;
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    const char *font_error = NULL;

    if (lua_isnoneornil(L, 2)) {
        /* Clear fallback. */
    } else if (lua_type(L, 2) == LUA_TSTRING) {
        const char *mode = lua_tostring(L, 2);
        if (strcmp(mode, "builtin") != 0) {
            return luaL_argerror(L, 2, "expected font object, 'builtin', or nil");
        }
        use_builtin = true;
    } else {
        fb_ud = lua_lvgl_check_font(L, 2);
    }

    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    lv_font_t *font = lua_lvgl_validate_font_locked(lv, ud, &font_error);
    if (!font) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", font_error);
    }

    if (!use_builtin && !fb_ud) {
        detach_fallback_locked(ud->record);
        lua_lvgl_unlock(L);
        lua_pushboolean(L, 1);
        return 1;
    }

    if (use_builtin) {
        detach_fallback_locked(ud->record);
        font->fallback = LV_FONT_DEFAULT;
        lua_lvgl_unlock(L);
        lua_pushboolean(L, 1);
        return 1;
    }

    lv_font_t *fb_font = lua_lvgl_validate_font_locked(lv, fb_ud, &font_error);
    if (!fb_font) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", font_error);
    }
    for (lua_lvgl_font_record_t *walk = fb_ud->record; walk; walk = walk->fallback_record) {
        if (walk == ud->record) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "lvgl font fallback cycle detected");
        }
    }
    detach_fallback_locked(ud->record);
    font_record_ref(fb_ud->record);
    ud->record->fallback_record = fb_ud->record;
    font->fallback = fb_font;
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_lvgl_font_measure(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_lvgl_check_font(L, 1);
    const char *text = luaL_checkstring(L, 2);
    int32_t max_width = LV_COORD_MAX;
    int32_t letter_space = 0;
    int32_t line_space = 0;
    static const char *const measure_fields[] = {"max_width", "letter_space", "line_space", NULL};

    lua_lvgl_check_opt_fields(L, 3, "measure", LUA_LVGL_OPT_FIELDS(measure_fields));
    if (lua_lvgl_opt_table(L, 3)) {
        if (lua_lvgl_has_field(L, 3, "max_width")) {
            max_width = lua_lvgl_get_opt_int_field(L, 3, "max_width", max_width);
            luaL_argcheck(L, max_width > 0, 3, "max_width must be positive");
        }
        letter_space = lua_lvgl_get_opt_int_field(L, 3, "letter_space", 0);
        line_space = lua_lvgl_get_opt_int_field(L, 3, "line_space", 0);
    }

    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    const char *font_error = NULL;
    lv_font_t *font = lua_lvgl_validate_font_locked(lv, ud, &font_error);
    if (!font) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "%s", font_error);
    }
    lv_point_t pt = {0, 0};
    lv_text_get_size(&pt, text, font, letter_space, line_space, max_width, LV_TEXT_FLAG_NONE);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, pt.x);
    lua_pushinteger(L, pt.y);
    return 2;
}

static int lua_lvgl_measure_text(lua_State *L)
{
    const char *text = luaL_checkstring(L, 1);
    int32_t max_width = LV_COORD_MAX;
    int32_t letter_space = 0;
    int32_t line_space = 0;
    lua_lvgl_font_ud_t *font_ud = NULL;
    static const char *const measure_fields[] = {"font", "max_width", "letter_space", "line_space", NULL};

    lua_lvgl_check_opt_fields(L, 2, "measure_text", LUA_LVGL_OPT_FIELDS(measure_fields));
    if (lua_lvgl_opt_table(L, 2)) {
        lua_getfield(L, 2, "font");
        if (!lua_isnil(L, -1)) {
            font_ud = lua_lvgl_check_font(L, -1);
        }
        lua_pop(L, 1);
        if (lua_lvgl_has_field(L, 2, "max_width")) {
            max_width = lua_lvgl_get_opt_int_field(L, 2, "max_width", max_width);
            luaL_argcheck(L, max_width > 0, 2, "max_width must be positive");
        }
        letter_space = lua_lvgl_get_opt_int_field(L, 2, "letter_space", 0);
        line_space = lua_lvgl_get_opt_int_field(L, 2, "line_space", 0);
    }

    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lv->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    const lv_font_t *font = LV_FONT_DEFAULT;
    if (font_ud) {
        const char *font_error = NULL;
        font = lua_lvgl_validate_font_locked(lv, font_ud, &font_error);
        if (!font) {
            lua_lvgl_unlock(L);
            return luaL_error(L, "%s", font_error);
        }
    } else if (lv->default_font && lv->default_font->valid && lv->default_font->font) {
        font = lv->default_font->font;
    }
    lv_point_t pt = {0, 0};
    lv_text_get_size(&pt, text, font, letter_space, line_space, max_width, LV_TEXT_FLAG_NONE);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, pt.x);
    lua_pushinteger(L, pt.y);
    return 2;
}

static int lua_lvgl_font_is_valid(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = lua_lvgl_check_font(L, 1);
    lua_lvgl_state_t *lv = lua_lvgl_state(L);
    bool valid = false;

    if (lua_lvgl_lock(L) == ESP_OK) {
        const char *err = NULL;
        valid = lua_lvgl_validate_font_locked(lv, ud, &err) != NULL;
        lua_lvgl_unlock(L);
    }
    lua_pushboolean(L, valid);
    return 1;
}

static int lua_lvgl_font_gc(lua_State *L)
{
    lua_lvgl_font_ud_t *ud = (lua_lvgl_font_ud_t *)lua_touserdata(L, 1);

    if (ud && ud->record) {
        lua_lvgl_font_record_t *record = ud->record;
        ud->record = NULL;
        font_record_unref(record);
    }
    return 0;
}

void lua_lvgl_register_font_metatable(lua_State *L)
{
    static const luaL_Reg font_methods[] = {
        {"delete", lua_lvgl_font_delete},
        {"set_size", lua_lvgl_font_set_size},
        {"set_fallback", lua_lvgl_font_set_fallback},
        {"measure", lua_lvgl_font_measure},
        {"is_valid", lua_lvgl_font_is_valid},
        {NULL, NULL},
    };

    if (luaL_newmetatable(L, LUA_LVGL_FONT_MT)) {
        lua_newtable(L);
        luaL_setfuncs(L, font_methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_lvgl_font_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushstring(L, LUA_LVGL_FONT_MT);
        lua_setfield(L, -2, "__name");
    }
    lua_pop(L, 1);
}

const luaL_Reg lua_lvgl_font_module_funcs[] = {
    {"font_load", lua_lvgl_font_load},
    {"set_default_font", lua_lvgl_set_default_font},
    {"measure_text", lua_lvgl_measure_text},
    {NULL, NULL},
};

#else

esp_err_t lua_lvgl_set_data_root(lua_lvgl_state_t *lv, const char *data_root)
{
    (void)lv;
    (void)data_root;
    return ESP_OK;
}

esp_err_t lua_lvgl_register_fs_locked(lua_lvgl_state_t *lv)
{
    (void)lv;
    return ESP_OK;
}

void lua_lvgl_release_fs_locked(lua_lvgl_state_t *lv)
{
    (void)lv;
}

void lua_lvgl_register_font_metatable(lua_State *L)
{
    (void)L;
}

void lua_lvgl_release_fonts_locked(lua_lvgl_state_t *lv)
{
    (void)lv;
}

lua_lvgl_font_ud_t *lua_lvgl_check_font(lua_State *L, int index)
{
    luaL_argerror(L, index, "LVGL tiny_ttf is disabled");
    return NULL;
}

lv_font_t *lua_lvgl_validate_font_locked(lua_lvgl_state_t *lv, const lua_lvgl_font_ud_t *ud, const char **out_error)
{
    (void)lv;
    (void)ud;
    *out_error = "LVGL tiny_ttf is disabled";
    return NULL;
}

void lua_lvgl_apply_default_font_locked(lua_lvgl_state_t *lv, lv_obj_t *obj)
{
    (void)lv;
    (void)obj;
}

static int lua_lvgl_font_load_disabled(lua_State *L)
{
    return luaL_error(L, "LVGL tiny_ttf is disabled");
}

static int lua_lvgl_measure_text_disabled(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TSTRING);
    const char *text = lua_tostring(L, 1);
    int32_t max_width = LV_COORD_MAX;
    int32_t letter_space = 0;
    int32_t line_space = 0;
    static const char *const measure_fields[] = {"max_width", "letter_space", "line_space", NULL};

    lua_lvgl_check_opt_fields(L, 2, "measure_text", LUA_LVGL_OPT_FIELDS(measure_fields));
    if (lua_lvgl_opt_table(L, 2)) {
        max_width = lua_lvgl_get_opt_int_field(L, 2, "max_width", max_width);
        letter_space = lua_lvgl_get_opt_int_field(L, 2, "letter_space", 0);
        line_space = lua_lvgl_get_opt_int_field(L, 2, "line_space", 0);
    }
    luaL_argcheck(L, max_width > 0, 2, "max_width must be positive");
    esp_err_t err = lua_lvgl_lock(L);
    if (err != ESP_OK) {
        return lua_lvgl_error_esp(L, "lock", err);
    }
    if (!lua_lvgl_state(L)->runtime_initialized) {
        lua_lvgl_unlock(L);
        return luaL_error(L, "lvgl runtime is not initialized");
    }
    lv_point_t pt = {0, 0};
    lv_text_get_size(&pt, text, LV_FONT_DEFAULT, letter_space, line_space, max_width, LV_TEXT_FLAG_NONE);
    lua_lvgl_unlock(L);
    lua_pushinteger(L, pt.x);
    lua_pushinteger(L, pt.y);
    return 2;
}

const luaL_Reg lua_lvgl_font_module_funcs[] = {
    {"font_load", lua_lvgl_font_load_disabled},
    {"set_default_font", lua_lvgl_font_load_disabled},
    {"measure_text", lua_lvgl_measure_text_disabled},
    {NULL, NULL},
};

#endif
