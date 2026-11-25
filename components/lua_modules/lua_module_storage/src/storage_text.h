/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <dirent.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/stat.h>
#include "claw_lua_module.h"

#define STORAGE_TEXT_PATH_MAX 1024
#define STORAGE_TEXT_WORK_BYTES 8192
#define STORAGE_TEXT_IO_BYTES 4096
#define STORAGE_TEXT_FRAGMENT_MAX 1024
#define STORAGE_TEXT_FILE_MAX (8 * 1024 * 1024)
#define STORAGE_TEXT_RESULT_DEFAULT 8192
#define STORAGE_TEXT_RESULT_MAX 32768
#define STORAGE_TEXT_DEPTH_MAX 16
#define STORAGE_TEXT_QUERY_MAX 256
#define STORAGE_TEXT_CONTEXT_MAX 4
#define STORAGE_TEXT_CONTEXT_BYTES 256
#define STORAGE_TEXT_SHA_SIZE 65
#define STORAGE_EDIT_SUFFIX_BYTES 14

typedef struct storage_context_t *storage_context_handle_t;
typedef struct storage_scope_t *storage_scope_handle_t;
typedef struct storage_sha_t *storage_sha_handle_t;
typedef struct storage_reader_t *storage_reader_handle_t;
typedef struct {
    size_t offset, line, column;
    size_t previous[STORAGE_TEXT_CONTEXT_MAX + 1];
    size_t previous_count;
} storage_position_t;

storage_context_handle_t storage_context_create(void);
void storage_context_delete(void *context);
void storage_register_locked(lua_State *L, const char *name, lua_CFunction function);
uint32_t storage_context_generation(lua_State *L);
void storage_context_changed(lua_State *L);
uint32_t storage_context_epoch(lua_State *L);

storage_scope_handle_t storage_scope_new(lua_State *L);
FILE *storage_scope_open(storage_scope_handle_t scope, unsigned slot, const char *path, const char *mode);
void storage_scope_close(storage_scope_handle_t scope, unsigned slot);
bool storage_scope_finish(storage_scope_handle_t scope, unsigned slot);
DIR *storage_scope_opendir(storage_scope_handle_t scope, unsigned slot, const char *path);
void storage_scope_closedir(storage_scope_handle_t scope, unsigned slot);
void *storage_work_new(lua_State *L, size_t bytes);
const char *storage_text_path(lua_State *L, int index, bool write, bool recursive);
bool storage_text_internal(const char *path);
int storage_text_error(lua_State *L, const char *code, const char *message);
size_t storage_text_option(
    lua_State *L, int options, const char *name, size_t fallback, size_t minimum, size_t maximum);
bool storage_text_boolean(lua_State *L, int options, const char *name, bool fallback);
const char *storage_text_string(lua_State *L, int index, size_t *length);
bool storage_text_fits(lua_State *L, int result, size_t maximum, size_t reserve);
bool storage_text_utf8(const char *text, size_t bytes);
int storage_text_stat(const char *path, struct stat *info);

storage_sha_handle_t storage_sha_new(lua_State *L);
bool storage_sha_reset(storage_sha_handle_t hash);
bool storage_sha_update(storage_sha_handle_t hash, const void *bytes, size_t length);
bool storage_sha_finish(storage_sha_handle_t hash, char output[STORAGE_TEXT_SHA_SIZE]);
// Hash the full file, classify UTF-8/NUL text, and derive the true cursor position.
const char *storage_fingerprint(lua_State *L, FILE *file, storage_sha_handle_t hash, void *work,
                                char output[STORAGE_TEXT_SHA_SIZE], size_t offset, storage_position_t *position, bool *text,
                                size_t *scanned, int64_t deadline);
storage_reader_handle_t storage_reader_new(lua_State *L, FILE *file, void *buffer);
void storage_reader_file(storage_reader_handle_t reader, FILE *file);
bool storage_reader_seek(storage_reader_handle_t reader, const storage_position_t *position);
void storage_reader_position(storage_reader_handle_t reader, storage_position_t *position);
// Returns 1 for a fragment (newline omitted), 0 at EOF, -1 on I/O/invalid UTF-8/NUL.
int storage_reader_fragment(
    storage_reader_handle_t reader, char *output, size_t maximum, size_t *length, bool *continued, bool *eof);
size_t storage_reader_bytes(storage_reader_handle_t reader);
void storage_text_cursor(
    lua_State *L, const char *path, const char *version, const storage_position_t *position);
bool storage_text_resume(lua_State *L, int options, const char *path, const char **version, size_t *offset);

int storage_read_lines(lua_State *L);
int storage_grep_files(lua_State *L);
int storage_edit_file(lua_State *L);
// Recovery runs under the module lock. Return NULL on success; never modifies SYSTEM.
const char *storage_edit_recover(lua_State *L, const char *path);
