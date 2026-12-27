/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Session-scoped files and asynchronous jobs. No task, VM or scheduler is duplicated.
#include "mcp_server_internal.h"
#include "mcp_server_apps.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include "esp_app_desc.h"
#include "lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "claw_paths.h"
#include "esp_random.h"

#define UPLOAD_CRC_POLYNOMIAL UINT32_C(0xedb88320)
static const char *text(const cJSON *args, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, key));
}

static size_t number(const cJSON *args, const char *key, size_t fallback)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(args, key);
    return value ? (size_t)value->valuedouble : fallback;
}

static bool filename_valid(const char *name)
{
    if (!name || !name[0] || strlen(name) > 72 || name[0] == '.' || strstr(name, "..")) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (!isalnum(*p) && *p != '.' && *p != '-' && *p != '_') {
            return false;
        }
    }
    size_t size = strlen(name);
    return size > 4 && !strcmp(name + size - 4, ".lua");
}

static char *workspace(const mcp_session_t *session)
{
    char *directory = NULL;
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    if (root && asprintf(&directory, "%s/mcp/%s", root, session->token) < 0) {
        directory = NULL;
    }
    return directory;
}

bool claw_mcp_owned_path(const mcp_session_t *session, const char *path)
{
    char *directory = workspace(session);
    size_t size = directory ? strlen(directory) : 0;
    bool ok = directory && path && !strncmp(directory, path, size) && path[size] == '/' &&
              filename_valid(path + size + 1) && !strchr(path + size + 1, '/');
    free(directory);
    return ok;
}

static bool directory_create(const char *path)
{
    struct stat info;
    return !stat(path, &info) ? S_ISDIR(info.st_mode) : (!mkdir(path, 0700) || errno == EEXIST);
}

static bool workspace_create(const char *path)
{
    char *parent = strdup(path);
    if (!parent) {
        return false;
    }
    *strrchr(parent, '/') = 0;
    bool ok = directory_create(parent) && directory_create(path);
    free(parent);
    return ok;
}

static unsigned file_count(const char *path)
{
    DIR *directory = opendir(path);
    if (!directory) {
        return MCP_SERVER_MAX_FILES;
    }
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
            ++count;
        }
    }
    closedir(directory);
    return count;
}

static cJSON *upload(const mcp_session_t *session, const cJSON *args)
{
    const char *name = text(args, "name"), *content = text(args, "content");
    size_t offset = number(args, "offset", 0), bytes = strlen(content);
    bool final = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(args, "final"));
    if (!filename_valid(name) || bytes > MCP_SERVER_CHUNK_BYTES || offset + bytes > MCP_SERVER_MAX_UPLOAD_BYTES) {
        return claw_mcp_tool_error("invalid_upload", "Use a simple .lua filename and bounded UTF-8 chunks");
    }
    char *directory = workspace(session), *staging = NULL, *published = NULL;
    cJSON *value = NULL;
    if (!directory || !workspace_create(directory) || asprintf(&staging, "%s/%s.part", directory, name) < 0) {
        goto failed;
    }
    struct stat info;
    bool exists = !stat(staging, &info);
    if ((!offset && !exists && file_count(directory) >= MCP_SERVER_MAX_FILES) || (offset && (!exists || (size_t)info.st_size != offset))) {
        value = claw_mcp_tool_error("upload_conflict", "Workspace full or offset differs from staged bytes; do not append blindly"); goto done;
    }
    FILE *file = fopen(staging, offset ? "ab" : "wb");
    if (!file) {
        goto failed;
    }
    bool ok = fwrite(content, 1, bytes, file) == bytes;
    if (fclose(file)) {
        ok = false;
    }
    if (!ok) {
        unlink(staging);
        goto failed;
    }
    value = cJSON_CreateObject();
    if (!value || !cJSON_AddNumberToObject(value, "next_offset", offset + bytes) || !cJSON_AddBoolToObject(value, "published", final)) {
        goto failed;
    }
    if (final) {
        uint32_t crc = UINT32_MAX;
        file = fopen(staging, "rb");
        if (!file) {
            goto failed;
        }
        unsigned char buffer[128];
        size_t read;
        while ((read = fread(buffer, 1, sizeof(buffer), file))) {
            for (size_t i = 0; i < read; ++i) {
                crc ^= buffer[i];
                for (unsigned bit = 0; bit < 8; ++bit) {
                    crc = (crc >> 1) ^ ((crc & 1) ? UPLOAD_CRC_POLYNOMIAL : 0);
                }
            }
        }
        ok = !ferror(file);
        if (fclose(file)) {
            ok = false;
        }
        if (!ok || asprintf(&published, "%s/%08lx-%s", directory, (unsigned long)esp_random(), name) < 0) {
            goto failed;
        }
        // Never replace a published source: active jobs must observe the version accepted at upload.
        if (strlen(published) >= CLAW_LUA_JOB_PATH_SIZE || !stat(published, &info) || rename(staging, published)) {
            goto failed;
        }
        char revision[9];
        snprintf(revision, sizeof(revision), "%08" PRIx32, crc ^ UINT32_MAX);
        if (!cJSON_AddStringToObject(value, "path", published) || !cJSON_AddStringToObject(value, "crc32", revision)) {
            goto failed;
        }
    }
    goto done;
failed:
    cJSON_Delete(value);
    value = claw_mcp_tool_error("upload_failed", "Cannot stage or publish the complete script; previous published versions remain unchanged");
done:
    free(directory); free(staging); free(published);
    return value;
}

static cJSON *parse_owned(char *json)
{
    cJSON *value = json ? cJSON_Parse(json) : NULL;
    claw_lua_runtime_buffer_free(json);
    return value;
}

static cJSON *get_job(claw_mcp_server_handle_t server, const claw_execution_context_t *context, const char *id)
{
    claw_lua_job_snapshot_t snapshot = {0};
    esp_err_t err = claw_lua_runtime_get(server->config.runtime, claw_lua_job_selector_guess(id), id, context, &snapshot);
    cJSON *value = err == ESP_OK ? cJSON_Parse(snapshot.json) : claw_mcp_tool_error("not_found", "Job is absent, expired or outside this session");
    claw_lua_runtime_snapshot_free(&snapshot);
    return value;
}

static cJSON *file_slice(const char *path, size_t offset, size_t maximum)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return claw_mcp_tool_error("not_found", "Result file expired or is unavailable");
    }
    char *buffer = malloc(maximum + 1);
    bool ok = buffer && !fseek(file, 0, SEEK_END);
    long size = ok ? ftell(file) : -1;
    ok = ok && size >= 0 && offset <= (size_t)size && !fseek(file, (long)offset, SEEK_SET);
    size_t read = ok ? fread(buffer, 1, maximum, file) : 0;
    ok = ok && !ferror(file);
    if (fclose(file)) {
        ok = false;
    }
    cJSON *value = ok ? cJSON_CreateObject() : NULL;
    if (value) {
        size_t complete = claw_mcp_utf8_prefix(buffer, read);
        if (read && !complete) {
            free(buffer);
            cJSON_Delete(value);
            return claw_mcp_tool_error("invalid_range", "Use a UTF-8 boundary and max_bytes >= 4");
        }
        read = complete;
        buffer[read] = 0;
        ok = cJSON_AddStringToObject(value, "text", buffer) && cJSON_AddNumberToObject(value, "next_offset", offset + read) &&
             cJSON_AddBoolToObject(value, "has_more", offset + read < (size_t)size);
    }
    free(buffer);
    if (!ok || !value) {
        cJSON_Delete(value);
        return claw_mcp_tool_error("read_failed", "Cannot read result range");
    }
    return value;
}

static cJSON *inspect(claw_mcp_server_handle_t server, const claw_execution_context_t *context, claw_lua_inspect_t query, const cJSON *args)
{
    char *input = args ? cJSON_PrintUnformatted(args) : strdup("{}"), *json = NULL;
    if (!input) {
        return NULL;
    }
    esp_err_t err = claw_lua_runtime_inspect(server->config.runtime, query, input, context, &json);
    free(input);
    cJSON *root = err == ESP_OK ? parse_owned(json) : NULL;
    if (err != ESP_OK) {
        claw_lua_runtime_buffer_free(json);
    }
    if (!root) {
        return claw_mcp_tool_error("inspection_failed", "Cannot inspect within the runtime's bounded VM budget");
    }
    cJSON *value = cJSON_DetachItemFromObjectCaseSensitive(root, "value");
    if (!value) {
        value = cJSON_Duplicate(root, true);
    }
    cJSON_Delete(root);
    return value;
}

cJSON *claw_mcp_development_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args)
{
    if (!strncmp(name, "app.", 4)) {
        return claw_mcp_apps_call(server, session, name, args);
    }
    claw_execution_context_t context;
    claw_mcp_context(session, &context);
    if (!strcmp(name, "device.describe")) {
        cJSON *value = cJSON_CreateObject();
        if (!value || !cJSON_AddStringToObject(value, "guide", MCP_SERVER_GUIDE) ||
                !cJSON_AddStringToObject(value, "system_root", claw_paths_get(CLAW_PATH_SYSTEM)) ||
                !cJSON_AddStringToObject(value, "data_root", claw_paths_get(CLAW_PATH_DATA)) ||
                !cJSON_AddNumberToObject(value, "max_request_bytes", MCP_SERVER_MAX_INPUT_BYTES) ||
                !cJSON_AddNumberToObject(value, "max_chunk_bytes", MCP_SERVER_CHUNK_BYTES) ||
                !cJSON_AddNumberToObject(value, "max_upload_bytes", MCP_SERVER_MAX_UPLOAD_BYTES) ||
                !cJSON_AddNumberToObject(value, "workspace_file_limit", MCP_SERVER_MAX_FILES)) {
            cJSON_Delete(value);
            return NULL;
        }
        if (!cJSON_AddBoolToObject(value, "app_development", server->config.apps != NULL) ||
                !cJSON_AddNumberToObject(value, "app_max_files", APP_PACKAGE_MAX_FILES) ||
                !cJSON_AddNumberToObject(value, "app_max_file_bytes", APP_PACKAGE_MAX_FILE_BYTES) ||
                !cJSON_AddNumberToObject(value, "app_max_package_bytes", APP_PACKAGE_MAX_BYTES) ||
                !cJSON_AddNumberToObject(value, "app_launcher_title_max_bytes", APP_REGISTRY_LAUNCHER_TITLE_BYTES - 1) ||
                !cJSON_AddNumberToObject(value, "app_launcher_args_max_bytes", APP_REGISTRY_LAUNCHER_ARGS_BYTES - 1)) {
            cJSON_Delete(value);
            return NULL;
        }
        const esp_app_desc_t *description = esp_app_get_description();
        if (!cJSON_AddStringToObject(value, "firmware_version", description->version) ||
                !cJSON_AddStringToObject(value, "idf_version", description->idf_ver) ||
                !cJSON_AddStringToObject(value, "lua_version", LUA_VERSION) ||
                !cJSON_AddNumberToObject(value, "lua_integer_bits", sizeof(lua_Integer) * CHAR_BIT)) {
            cJSON_Delete(value);
            return NULL;
        }
        return value;
    }
    if (!strcmp(name, "lua.modules")) {
        return inspect(server, &context, CLAW_LUA_INSPECT_MODULES, NULL);
    }
    if (!strcmp(name, "lua.probe")) {
        return inspect(server, &context, CLAW_LUA_INSPECT_DISPLAY, NULL);
    }
    if (!strcmp(name, "lua.reference")) {
        return claw_mcp_references(server, args);
    }
    if (!strcmp(name, "lua.upload")) {
        return upload(session, args);
    }
    const char *path = text(args, "path"), *id = text(args, "job_id");
    if (!strcmp(name, "lua.check")) {
        if (!claw_mcp_owned_path(session, path)) {
            return claw_mcp_tool_error("path_denied", "Check only a published path from this session");
        }
        return inspect(server, &context, CLAW_LUA_INSPECT_CHECK, args);
    }
    if (!strcmp(name, "lua.start")) {
        if (!claw_mcp_owned_path(session, path)) {
            return claw_mcp_tool_error("path_denied", "Run only a published path from this session");
        }
        const cJSON *arguments = cJSON_GetObjectItemCaseSensitive(args, "args");
        char *json = arguments ? cJSON_PrintUnformatted(arguments) : strdup("{}");
        if (!json) {
            return NULL;
        }
        claw_lua_request_t request = {.path = path, .args_json = json, .name = text(args, "name"),
                                      .timeout_ms = number(args, "timeout_ms", 0), .timeout_set = cJSON_HasObjectItem(args, "timeout_ms"),
                                      .max_inline_result_bytes = MCP_SERVER_INLINE_BYTES
                                     };
        claw_lua_job_id_t accepted;
        esp_err_t err = claw_lua_runtime_submit(server->config.runtime, &request, &context, accepted);
        free(json);
        if (err != ESP_OK) {
            return claw_mcp_tool_error(err == CLAW_LUA_ERR_BUSY ? "busy" : "submit_failed", esp_err_to_name(err));
        }
        cJSON *value = cJSON_CreateObject();
        if (!value || !cJSON_AddStringToObject(value, "job_id", accepted) || !cJSON_AddStringToObject(value, "status", "accepted")) {
            cJSON_Delete(value);
            return NULL;
        }
        return value;
    }
    if (!strcmp(name, "lua.jobs")) {
        if (id) {
            return get_job(server, &context, id);
        }
        char *json = NULL;
        if (claw_lua_runtime_list(server->config.runtime, &context, &json) != ESP_OK) {
            return claw_mcp_tool_error("query_failed", "Cannot list jobs");
        }
        cJSON *jobs = parse_owned(json), *value = cJSON_CreateObject();
        if (!jobs || !value) {
            cJSON_Delete(jobs);
            cJSON_Delete(value);
            return NULL;
        }
        // The advertised 2025 profile requires structuredContent to be an object.
        cJSON_AddItemToObjectCS(value, "jobs", jobs);
        return value;
    }
    if (!strcmp(name, "lua.cancel")) {
        if (!id || !id[0]) {
            return claw_mcp_tool_error("invalid_argument", "Missing job_id");
        }
        claw_lua_job_snapshot_t snapshot = {0};
        esp_err_t err = claw_lua_runtime_cancel(server->config.runtime, claw_lua_job_selector_guess(id), id, &context, &snapshot);
        if (err != ESP_OK) {
            if (err == ESP_ERR_NO_MEM && snapshot.job_id[0] != '\0') {
                cJSON *minimal = cJSON_CreateObject();
                if (!minimal || !cJSON_AddStringToObject(minimal, "job_id", snapshot.job_id) ||
                        !cJSON_AddStringToObject(minimal, "status", claw_lua_job_status_name(snapshot.status))) {
                    cJSON_Delete(minimal);
                    claw_lua_runtime_snapshot_free(&snapshot);
                    return NULL;
                }
                claw_lua_runtime_snapshot_free(&snapshot);
                return minimal;
            }
            claw_lua_runtime_snapshot_free(&snapshot);
            return err == ESP_ERR_NO_MEM ? NULL : claw_mcp_tool_error("not_found", "Job is absent or outside this session");
        }
        cJSON *value = cJSON_Parse(snapshot.json);
        claw_lua_runtime_snapshot_free(&snapshot);
        return value;
    }
    if (!strcmp(name, "lua.logs")) {
        const char *sequence = text(args, "since_seq");
        uint64_t since = 0;
        if (sequence) {
            if (!sequence[0]) {
                return claw_mcp_tool_error("invalid_cursor", "since_seq is a uint64 decimal string");
            }
            for (const unsigned char *p = (const unsigned char *)sequence; *p; ++p) {
                if (*p < '0' || *p > '9' || since > (UINT64_MAX - (*p - '0')) / 10) {
                    return claw_mcp_tool_error("invalid_cursor", "since_seq is a uint64 decimal string");
                }
                since = since * 10 + (*p - '0');
            }
        }
        char *json = NULL;
        return claw_lua_runtime_tail(server->config.runtime, claw_lua_job_selector_guess(id), id, &context, since,
                                     number(args, "max_bytes", MCP_SERVER_INLINE_BYTES), &json) == ESP_OK
               ? parse_owned(json) : claw_mcp_tool_error("not_found", "Logs absent or outside this session");
    }
    if (!strcmp(name, "lua.result")) {
        cJSON *job = get_job(server, &context, id);
        const char *result = text(cJSON_GetObjectItemCaseSensitive(job, "result_ref"), "path");
        if (!result) {
            return job;
        }
        cJSON *value = file_slice(result, number(args, "offset", 0), number(args, "max_bytes", MCP_SERVER_CHUNK_BYTES));
        cJSON_Delete(job);
        return value;
    }
    if (!strcmp(name, "lua.remove")) {
        if (!claw_mcp_owned_path(session, path)) {
            return claw_mcp_tool_error("path_denied", "Remove only this session's published files");
        }
        // Runtime reads source after acceptance. Do not unlink any source while owned jobs are active.
        char *json = NULL;
        if (claw_lua_runtime_list(server->config.runtime, &context, &json) != ESP_OK) {
            return claw_mcp_tool_error("busy", "Cannot establish job state");
        }
        bool busy = strstr(json, "\"status\":\"running\"") || strstr(json, "\"status\":\"queued\"") || strstr(json, "\"status\":\"stopping\"");
        free(json);
        if (busy) {
            return claw_mcp_tool_error("busy", "Finish or cancel owned jobs before removing files");
        }
        if (unlink(path)) {
            return claw_mcp_tool_error("remove_failed", "Published file is unavailable");
        }
        return cJSON_Parse("{\"removed\":true}");
    }
    return claw_mcp_tool_error("not_supported", "Unknown development operation");
}
