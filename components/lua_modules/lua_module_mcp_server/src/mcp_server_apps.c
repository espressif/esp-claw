/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mcp_server_apps.h"
#include "claw_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *field(const cJSON *args, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, key));
}

cJSON *claw_mcp_app_check(claw_mcp_server_handle_t server, const mcp_session_t *session, const char *id, const char *directory)
{
    app_registry_validation_issue_t issue;
    esp_err_t err = app_registry_validate_details(id, directory, &issue);
    if (err != ESP_OK) {
        cJSON *result = claw_mcp_tool_error("invalid_package", issue.message ? issue.message : esp_err_to_name(err));
        cJSON *error = cJSON_GetObjectItemCaseSensitive(result, "error");
        if (error) {
            if (issue.field) {
                cJSON_AddStringToObject(error, "field", issue.field);
            }
            if (issue.path) {
                cJSON_AddStringToObject(error, "path", issue.path);
            }
            cJSON_AddStringToObject(error, "detail", esp_err_to_name(err));
        }
        free(issue.path);
        return result;
    }
    app_package_handle_t package = NULL;
    err = app_package_create(&(app_package_config_t) {
        .directory = directory
    }, &package);
    char revision[APP_PACKAGE_REVISION_SIZE];
    if (err == ESP_OK) {
        err = app_package_revision(package, revision);
    }
    claw_execution_context_t context;
    claw_mcp_context(session, &context);
    cJSON *failure = NULL;
    for (size_t i = 0; err == ESP_OK && i < app_package_file_count(package); ++i) {
        const char *relative = app_package_file(package, i);
        size_t bytes = strlen(relative);
        if (bytes < 4 || strcmp(relative + bytes - 4, ".lua")) {
            continue;
        }
        char *path = NULL, *text = NULL, *arguments = NULL;
        cJSON *args = cJSON_CreateObject();
        if (asprintf(&path, "%s/%s", directory, relative) < 0 || !args || !cJSON_AddStringToObject(args, "path", path)) {
            err = ESP_ERR_NO_MEM;
        }
        if (err == ESP_OK) {
            arguments = cJSON_PrintUnformatted(args);
            if (!arguments) {
                err = ESP_ERR_NO_MEM;
            }
        }
        if (err == ESP_OK) {
            err = claw_lua_runtime_inspect(server->config.runtime, CLAW_LUA_INSPECT_CHECK, arguments, &context, &text);
        }
        cJSON *root = text ? cJSON_Parse(text) : NULL;
        cJSON *check = root ? cJSON_DetachItemFromObjectCaseSensitive(root, "value") : NULL;
        if (!check && root) {
            check = cJSON_Duplicate(root, true);
        }
        cJSON_Delete(root);
        if (err == ESP_OK && (!check || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(check, "valid")))) {
            failure = claw_mcp_tool_error("invalid_lua", "Package Lua syntax check failed; nothing was executed");
            if (failure && check) {
                cJSON_AddStringToObject(failure, "path", relative);
                cJSON_AddItemToObject(failure, "check", check);
                check = NULL;
            }
            err = ESP_ERR_INVALID_ARG;
        }
        free(path); free(text); free(arguments); cJSON_Delete(args); cJSON_Delete(check);
    }
    cJSON *value = NULL;
    if (err == ESP_OK) {
        value = cJSON_CreateObject();
        if (value) {
            cJSON_AddBoolToObject(value, "valid", true);
            cJSON_AddStringToObject(value, "app_id", id);
            cJSON_AddStringToObject(value, "revision", revision);
            cJSON_AddNumberToObject(value, "files", app_package_file_count(package));
            cJSON_AddNumberToObject(value, "total_bytes", app_package_bytes(package));
        }
    }
    app_package_delete(package);
    return value ? value : failure ? failure : claw_mcp_tool_error("validation_failed", esp_err_to_name(err));
}

cJSON *claw_mcp_app_reference(claw_mcp_server_handle_t server, const cJSON *args)
{
    if (!server->config.apps) {
        return claw_mcp_tool_error("unavailable", "Host did not enable App development");
    }
    const char *topic = field(args, "topic");
    bool quickstart = !strcmp(topic, "quickstart");
    if (quickstart && (cJSON_HasObjectItem(args, "offset") || cJSON_HasObjectItem(args, "max_bytes"))) {
        return claw_mcp_tool_error("invalid_range", "The quickstart returns one bounded project object; omit offset and max_bytes");
    }
    cJSON *query = cJSON_Duplicate(args, true);
    if (!query) {
        return NULL;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(query, "topic");
    cJSON_AddStringToObject(query, "module", "app");
    cJSON_AddStringToObject(query, "kind", quickstart ? "quickstart" : !strcmp(topic, "spec") ? "package_spec" :
                            !strcmp(topic, "example") ? "example" : "doc");
    cJSON *result = claw_mcp_references(server, query);
    cJSON_Delete(query);
    if (!quickstart || !result || cJSON_HasObjectItem(result, "error")) {
        return result;
    }
    const char *text = field(result, "text"), *sha256 = field(result, "sha256");
    cJSON *project = text && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "has_more"))
                     ? claw_json_parse_bounded(text, strlen(text), MCP_SERVER_CHUNK_BYTES) : NULL;
    cJSON *upload = cJSON_IsObject(project) ? cJSON_AddObjectToObject(project, "upload") : NULL;
    bool ok = upload && sha256 && cJSON_AddStringToObject(project, "sha256", sha256) &&
              cJSON_AddNumberToObject(upload, "file_max_bytes", APP_PACKAGE_MAX_FILE_BYTES) &&
              cJSON_AddNumberToObject(upload, "chunk_max_decoded_bytes", MCP_SERVER_CHUNK_BYTES) &&
              cJSON_AddNumberToObject(upload, "package_max_bytes", APP_PACKAGE_MAX_BYTES);
    cJSON_Delete(result);
    if (ok) {
        return project;
    }
    cJSON_Delete(project);
    return claw_mcp_tool_error("unavailable", "The firmware quickstart is unreadable; update SYSTEM with this firmware");
}

static cJSON *list(claw_mcp_server_handle_t server, const cJSON *args)
{
    char *text = NULL;
    esp_err_t err = claw_app_service_list(server->config.apps, &text);
    cJSON *apps = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (err != ESP_OK || !apps) {
        cJSON_Delete(apps);
        return claw_mcp_tool_error("unavailable", "App registry is not ready");
    }
    const char *id = field(args, "app_id");
    cJSON *result = NULL;
    if (!id) {
        result = cJSON_CreateObject();
        if (result) {
            cJSON_AddItemToObject(result, "apps", apps);
            apps = NULL;
        }
    } else {
        const cJSON *entry;
        cJSON_ArrayForEach(entry, apps) if (!strcmp(field(entry, "app_id"), id)) {
            result = cJSON_Duplicate(entry, true);
            break;
        }
        char revision[APP_PACKAGE_REVISION_SIZE];
        if (result && app_registry_revision(id, revision) == ESP_OK) {
            cJSON_AddStringToObject(result, "revision", revision);
        }
    }
    cJSON_Delete(apps);
    return result ? result : claw_mcp_tool_error("not_found", "App is not installed");
}

cJSON *claw_mcp_apps_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args)
{
    if (!server->config.apps) {
        return claw_mcp_tool_error("unavailable", "Host did not enable App development");
    }
    if (!strcmp(name, "app.reference")) {
        return claw_mcp_app_reference(server, args);
    }
    if (!strcmp(name, "app.list")) {
        return list(server, args);
    }
    if (!strcmp(name, "app.begin") || !strcmp(name, "app.upload") || !strcmp(name, "app.files") || !strcmp(name, "app.discard")) {
        return claw_mcp_app_workspace_call(session, name, args);
    }
    if (!strcmp(name, "app.status") || !strcmp(name, "app.logs") || !strcmp(name, "app.stop")) {
        return claw_mcp_development_call(server, session, !strcmp(name, "app.status") ? "lua.jobs" :
                                         !strcmp(name, "app.logs") ? "lua.logs" : "lua.cancel", args);
    }
    const char *id = field(args, "app_id");
    if (!app_registry_id_is_valid(id)) {
        return claw_mcp_tool_error("invalid_app_id", "Invalid App id");
    }
    claw_execution_context_t context;
    claw_mcp_context(session, &context);
    esp_err_t err;
    if (!strcmp(name, "app.start")) {
        const cJSON *arguments = cJSON_GetObjectItemCaseSensitive(args, "args");
        char *text = arguments ? cJSON_PrintUnformatted(arguments) : NULL;
        if (arguments && !text) {
            return NULL;
        }
        claw_lua_job_id_t job;
        err = claw_app_service_start(server->config.apps, id, text,
                                     cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(args, "replace"))
                                     ? CLAW_APP_START_REPLACE : CLAW_APP_START_STRICT, &context, job);
        free(text);
        if (err == ESP_OK) {
            cJSON *value = cJSON_CreateObject();
            if (value) {
                cJSON_AddStringToObject(value, "job_id", job);
                cJSON_AddStringToObject(value, "app_id", id);
                cJSON_AddStringToObject(value, "status", "accepted");
            }
            return value;
        }
    } else if (!strcmp(name, "app.remove")) {
        err = claw_app_service_remove(server->config.apps, id, field(args, "expected_revision"));
        if (err == ESP_OK) {
            cJSON *value = cJSON_CreateObject();
            if (value) {
                cJSON_AddBoolToObject(value, "removed", true);
            } return value;
        }
    } else {
        char *directory = claw_mcp_app_directory(session, id);
        if (!directory) {
            return NULL;
        }
        cJSON *check = claw_mcp_app_check(server, session, id, directory);
        if (!strcmp(name, "app.validate") || !check || cJSON_HasObjectItem(check, "error")) {
            free(directory);
            return check;
        }
        const char *revision = field(check, "revision"), *wanted = field(args, "revision");
        if (!revision || !wanted || strcmp(wanted, revision)) {
            cJSON_Delete(check);
            free(directory);
            return claw_mcp_tool_error("revision_conflict", "Staging changed; validate and review the complete revision again");
        }
        app_registry_install_result_t installed;
        err = claw_app_service_install(server->config.apps, &(app_registry_install_config_t) {
            .app_id = id,
            .source_directory = directory, .expected_revision = field(args, "expected_revision")
        }, &installed);
        free(directory);
        if (err == ESP_OK) {
            cJSON_AddBoolToObject(check, "installed", true);
            cJSON_AddBoolToObject(check, "cleanup_pending", installed.cleanup_pending);
            return check;
        }
        cJSON_Delete(check);
    }
    return claw_mcp_tool_error(err == CLAW_LUA_ERR_BUSY || err == ESP_ERR_TIMEOUT ? "busy" :
                               err == ESP_ERR_INVALID_STATE ? "conflict_or_readonly" : "app_operation_failed", esp_err_to_name(err));
}
