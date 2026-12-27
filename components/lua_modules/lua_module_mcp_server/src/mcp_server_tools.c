/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Typed development tools are protocol adapters, not a second job registry.
#include "mcp_server_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
typedef struct {
    const char *name, *description, *schema;
    bool readonly;
} tool_definition_t;
static const tool_definition_t definitions[] = {
    {"device.describe", "Read this first: Lua workflow, device paths and transport limits.", "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", true},
    {"lua.modules", "List runtime limits and the registered modules with their documentation paths. Presence does not prove hardware readiness.", "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", true},
    {
        "lua.reference", "Read firmware API docs or examples. Use kind=sections and module to discover section ids, then read a doc with section. Follow next_offset while has_more. kind=index lists references.",
        "{\"type\":\"object\",\"properties\":{\"module\":{\"type\":\"string\",\"maxLength\":63},\"kind\":{\"type\":\"string\",\"enum\":[\"doc\",\"example\",\"index\",\"sections\"]},\"path\":{\"type\":\"string\",\"maxLength\":255},\"section\":{\"type\":\"string\",\"maxLength\":95},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":1048576},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":8192}},\"additionalProperties\":false}", true
    },
    {
        "lua.probe", "Read display service readiness and exclusive use without acquiring the panel. State is a snapshot.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\",\"enum\":[\"display\"]}},\"required\":[\"topic\"],\"additionalProperties\":false}", true
    },
    {
        "lua.upload", "Stage a UTF-8 Lua file in this session's DATA workspace. Start offset=0; append at returned next_offset. final=true publishes an immutable versioned path. Never execute until publication.",
        "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\",\"maxLength\":63},\"content\":{\"type\":\"string\",\"maxLength\":8192},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":65536},\"final\":{\"type\":\"boolean\"}},\"required\":[\"name\",\"content\"],\"additionalProperties\":false}", false
    },
    {
        "lua.check", "Compile an uploaded Lua path without executing it or probing hardware. Syntax success is not runtime success.",
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"maxLength\":255}},\"required\":[\"path\"],\"additionalProperties\":false}", true
    },
    {
        "lua.start", "Start an uploaded immutable Lua script asynchronously. Returns acceptance, not completion. args is the script's global args. A finite timeout is recommended; zero runs until cancellation.",
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"maxLength\":255},\"args\":{\"type\":\"object\"},\"name\":{\"type\":\"string\",\"maxLength\":31},\"timeout_ms\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":120000}},\"required\":[\"path\"],\"additionalProperties\":false}", false
    },
    {
        "lua.jobs", "List this session's jobs, or get a status/result snapshot by job_id.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31}},\"additionalProperties\":false}", true
    },
    {
        "lua.logs", "Read bounded job logs. Pass the previous log_next_seq as since_seq; log_truncated means retained history was lost.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31},\"since_seq\":{\"type\":\"string\",\"maxLength\":20},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":8192}},\"required\":[\"job_id\"],\"additionalProperties\":false}", true
    },
    {
        "lua.cancel", "Request cooperative cancellation of an owned job. Poll until terminal status to confirm resource cleanup.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31}},\"required\":[\"job_id\"],\"additionalProperties\":false}", false
    },
    {
        "lua.result", "Read a large JSON result by job_id, never by an arbitrary filesystem path. Paginate using next_offset.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":131072},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":8192}},\"required\":[\"job_id\"],\"additionalProperties\":false}", true
    },
    {
        "lua.remove", "Remove a published file owned by this session after its jobs finish. Does not touch SYSTEM, Apps or Skills.",
        "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"maxLength\":255}},\"required\":[\"path\"],\"additionalProperties\":false}", false
    },
    {
        "app.reference", "Read the upload-ready photo App quickstart (no pagination), package spec, development guide or Lua starter example.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\",\"enum\":[\"quickstart\",\"spec\",\"guide\",\"example\"]},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":1048576},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":8192}},\"required\":[\"topic\"],\"additionalProperties\":false}", true
    },
    {
        "app.list", "List installed Apps or inspect one App including its CRC32 package revision and readonly/runtime origin.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63}},\"additionalProperties\":false}", true
    },
    {
        "app.begin", "Create or resume a session App project. Four projects per session; this never changes an installed App.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63}},\"required\":[\"app_id\"],\"additionalProperties\":false}", false
    },
    {
        "app.upload", "Upload a package-relative file in UTF-8 or base64. Offset counts decoded bytes; append only at next_offset. final completes one file. Include launcher.json, scripts and all assets.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63},\"path\":{\"type\":\"string\",\"maxLength\":191},\"content\":{\"type\":\"string\",\"maxLength\":10924},\"encoding\":{\"type\":\"string\",\"enum\":[\"utf8\",\"base64\"]},\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":524288},\"final\":{\"type\":\"boolean\"}},\"required\":[\"app_id\",\"path\",\"content\"],\"additionalProperties\":false}", false
    },
    {
        "app.files", "Inventory the current session project, including staging files. CRC32 revision is not an authenticity check.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63}},\"required\":[\"app_id\"],\"additionalProperties\":false}", true
    },
    {
        "app.validate", "Validate the complete manifest, entry, assets, file quotas and every Lua file's syntax. Does not execute code or probe hardware.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63}},\"required\":[\"app_id\"],\"additionalProperties\":false}", true
    },
    {
        "app.install", "Install the validated staging revision. Omit expected_revision to create a DATA package; updating requires the exact installed revision. Running Apps block installation. Success consumes staging.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63},\"revision\":{\"type\":\"string\",\"maxLength\":8},\"expected_revision\":{\"type\":\"string\",\"maxLength\":8}},\"required\":[\"app_id\",\"revision\"],\"additionalProperties\":false}", false
    },
    {
        "app.start", "Start an installed App through the same lifecycle as Launcher (exclusive display, cancel-only lifetime). Returns an async receipt. Explicit replace only cancels this session's previous work.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63},\"args\":{\"type\":\"object\"},\"replace\":{\"type\":\"boolean\"}},\"required\":[\"app_id\"],\"additionalProperties\":false}", false
    },
    {
        "app.status", "Get this session's App job status and structured result; job_id comes from app.start.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31}},\"required\":[\"job_id\"],\"additionalProperties\":false}", true
    },
    {
        "app.logs", "Read App job logs incrementally. Retain log_next_seq and check log_truncated; access is session scoped.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31},\"since_seq\":{\"type\":\"string\",\"maxLength\":20},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":8192}},\"required\":[\"job_id\"],\"additionalProperties\":false}", true
    },
    {
        "app.stop", "Cooperatively stop this session's App job and its children. Poll status to confirm hardware cleanup.",
        "{\"type\":\"object\",\"properties\":{\"job_id\":{\"type\":\"string\",\"maxLength\":31}},\"required\":[\"job_id\"],\"additionalProperties\":false}", false
    },
    {
        "app.remove", "Uninstall a DATA App at the expected revision. Running and readonly SYSTEM Apps cannot be removed.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63},\"expected_revision\":{\"type\":\"string\",\"maxLength\":8}},\"required\":[\"app_id\",\"expected_revision\"],\"additionalProperties\":false}", false
    },
    {
        "app.discard", "Delete only this session's staged App project; installed packages remain intact.",
        "{\"type\":\"object\",\"properties\":{\"app_id\":{\"type\":\"string\",\"maxLength\":63}},\"required\":[\"app_id\"],\"additionalProperties\":false}", false
    },
};
static const tool_definition_t *find_definition(const char *name)
{
    if (name) {
        for (size_t i = 0; i < sizeof(definitions) / sizeof(*definitions); ++i) {
            if (!strcmp(name, definitions[i].name)) {
                return &definitions[i];
            }
        }
    }
    return NULL;
}

bool claw_mcp_development_tool(const char *name)
{
    return find_definition(name) != NULL;
}
#else
bool claw_mcp_development_tool(const char *name)
{
    (void)name;
    return false;
}
#endif

cJSON *claw_mcp_tool_result(cJSON *value, bool failed)
{
    if (!cJSON_IsObject(value)) {
        cJSON_Delete(value);
        return NULL;
    }
    cJSON *result = cJSON_CreateObject();
    cJSON *content = result ? cJSON_AddArrayToObject(result, "content") : NULL;
    cJSON *item = content ? cJSON_CreateObject() : NULL;
    char *text = value ? cJSON_PrintUnformatted(value) : NULL;
    bool ok = item && text && cJSON_AddStringToObject(item, "type", "text") && cJSON_AddStringToObject(item, "text", text) &&
              cJSON_AddBoolToObject(result, "isError", failed);
    free(text);
    if (!ok) {
        cJSON_Delete(value);
        cJSON_Delete(item);
        cJSON_Delete(result);
        return NULL;
    }
    cJSON_AddItemToArray(content, item);
    cJSON_AddItemToObjectCS(result, "structuredContent", value);
    return result;
}

cJSON *claw_mcp_tool_error(const char *code, const char *message)
{
    cJSON *value = cJSON_CreateObject();
    cJSON *error = value ? cJSON_AddObjectToObject(value, "error") : NULL;
    if (!error || !cJSON_AddStringToObject(error, "code", code) || !cJSON_AddStringToObject(error, "message", message)) {
        cJSON_Delete(value); return NULL;
    }
    return value;
}

#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
bool claw_mcp_development_catalog(cJSON *tools)
{
    for (size_t i = 0; i < sizeof(definitions) / sizeof(*definitions); ++i) {
        const tool_definition_t *definition = &definitions[i];
        cJSON *tool = cJSON_CreateObject(), *schema = cJSON_Parse(definition->schema);
        cJSON *annotations = tool ? cJSON_AddObjectToObject(tool, "annotations") : NULL;
        if (!tool || !schema || !annotations || !cJSON_AddStringToObject(tool, "name", definition->name) ||
                !cJSON_AddStringToObject(tool, "description", definition->description) ||
                !cJSON_AddBoolToObject(annotations, "readOnlyHint", definition->readonly)) {
            cJSON_Delete(tool); cJSON_Delete(schema); return false;
        }
        cJSON_AddItemToObjectCS(tool, "inputSchema", schema);
        cJSON_AddItemToArray(tools, tool);
    }
    return true;
}
#else
bool claw_mcp_development_catalog(cJSON *tools)
{
    (void)tools;
    return true;
}
#endif

cJSON *claw_mcp_tools_list(claw_mcp_server_handle_t server)
{
    cJSON *result = cJSON_CreateObject();
    cJSON *tools = result ? cJSON_AddArrayToObject(result, "tools") : NULL;
    if (!tools || (server->config.development_enabled && !claw_mcp_development_catalog(tools))) {
        goto fail;
    }
    for (size_t i = 0; i < server->script_count; ++i) {
        const claw_mcp_script_config_t *script = &server->scripts[i].config;
        cJSON *tool = cJSON_CreateObject();
        if (!tool) {
            goto fail;
        }
        cJSON_AddItemToArray(tools, tool);
        cJSON *schema = cJSON_AddObjectToObject(tool, "inputSchema");
        cJSON *properties = schema ? cJSON_AddObjectToObject(schema, "properties") : NULL;
        if (!properties || !cJSON_AddStringToObject(tool, "name", script->name) ||
                !cJSON_AddStringToObject(tool, "description", script->description) ||
                !cJSON_AddStringToObject(schema, "type", "object") || !cJSON_AddBoolToObject(schema, "additionalProperties", false)) {
            goto fail;
        }
        for (size_t j = 0; j < script->property_count; ++j) {
            cJSON *property = cJSON_AddObjectToObject(properties, script->properties[j]);
            if (!property || !cJSON_AddStringToObject(property, "type", "string")) {
                goto fail;
            }
        }
    }
    return result;
fail:
    cJSON_Delete(result); return NULL;
}

#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
static bool arguments_valid(const tool_definition_t *definition, const cJSON *args)
{
    cJSON *schema = cJSON_Parse(definition->schema);
    if (!schema) {
        return false;
    }
    const cJSON *properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");
    const cJSON *required = cJSON_GetObjectItemCaseSensitive(schema, "required"), *item;
    bool valid = true;
    cJSON_ArrayForEach(item, required) if (!cJSON_GetObjectItemCaseSensitive(args, item->valuestring)) {
        valid = false;
    }
    cJSON_ArrayForEach(item, args) {
        const cJSON *property = cJSON_GetObjectItemCaseSensitive(properties, item->string);
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(property, "type"));
        if (!type) {
            valid = false;
            break;
        }
        for (const cJSON *other = args->child; other != item; other = other->next) {
            if (!strcmp(other->string, item->string)) {
                valid = false;
            }
        }
        if (!strcmp(type, "string")) {
            const cJSON *maximum = cJSON_GetObjectItemCaseSensitive(property, "maxLength");
            if (!cJSON_IsString(item) || (maximum && strlen(item->valuestring) > maximum->valuedouble)) {
                valid = false;
            }
            const cJSON *choices = cJSON_GetObjectItemCaseSensitive(property, "enum"), *choice;
            if (choices && cJSON_IsString(item)) {
                bool found = false;
                cJSON_ArrayForEach(choice, choices) if (!strcmp(choice->valuestring, item->valuestring)) {
                    found = true;
                }
                if (!found) {
                    valid = false;
                }
            }
        } else if (!strcmp(type, "integer")) {
            const cJSON *minimum = cJSON_GetObjectItemCaseSensitive(property, "minimum"), *maximum = cJSON_GetObjectItemCaseSensitive(property, "maximum");
            if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || floor(item->valuedouble) != item->valuedouble ||
                    (minimum && item->valuedouble < minimum->valuedouble) || (maximum && item->valuedouble > maximum->valuedouble)) {
                valid = false;
            }
        } else if (!strcmp(type, "object") && !cJSON_IsObject(item)) {
            valid = false;
        } else if (!strcmp(type, "boolean") && !cJSON_IsBool(item)) {
            valid = false;
        }
    }
    cJSON_Delete(schema);
    return valid;
}
#endif

cJSON *claw_mcp_tools_call(claw_mcp_server_handle_t server, mcp_session_t *session, const char *name, const cJSON *args)
{
#if CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
    const tool_definition_t *definition = find_definition(name);
    if (definition) {
        if (!server->config.development_enabled || !arguments_valid(definition, args)) {
            return NULL;
        }
        cJSON *value = claw_mcp_development_call(server, session, name, args);
        return value ? claw_mcp_tool_result(value, cJSON_HasObjectItem(value, "error") && !cJSON_HasObjectItem(value, "job_id")) : NULL;
    }
#endif
    const claw_mcp_script_config_t *script = NULL;
    for (size_t i = 0; i < server->script_count; ++i) {
        if (!strcmp(server->scripts[i].config.name, name)) {
            script = &server->scripts[i].config;
        }
    }
    if (!script) {
        return NULL;
    }
    const cJSON *property;
    cJSON_ArrayForEach(property, args) {
        bool found = false;
        for (size_t i = 0; i < script->property_count; ++i) {
            if (!strcmp(property->string, script->properties[i])) {
                found = true;
            }
        }
        if (!found || !cJSON_IsString(property)) {
            return NULL;
        }
        for (const cJSON *other = args->child; other != property; other = other->next) {
            if (!strcmp(other->string, property->string)) {
                return NULL;
            }
        }
    }
    char *arguments = args ? cJSON_PrintUnformatted(args) : strdup("{}");
    if (!arguments) {
        return NULL;
    }
    claw_execution_context_t context;
    claw_mcp_context(session, &context);
    claw_lua_request_t request = {.path = script->path, .args_json = arguments, .timeout_ms = script->timeout_ms,
                                  .timeout_set = true, .max_inline_result_bytes = MCP_SERVER_INLINE_BYTES
                                 };
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_submit(server->config.runtime, &request, &context, id);
    free(arguments);
    if (err != ESP_OK) {
        return claw_mcp_tool_result(claw_mcp_tool_error("submit_failed", esp_err_to_name(err)), true);
    }
    claw_lua_job_snapshot_t snapshot = {0};
    err = claw_lua_runtime_wait(server->config.runtime, CLAW_LUA_JOB_BY_ID, id, &context, MCP_SERVER_POLL_MS, &snapshot);
    cJSON *value = err == ESP_OK ? cJSON_Parse(snapshot.json) : claw_mcp_tool_error("receipt_failed", "Job accepted; inspect jobs before retrying");
    bool failed = err != ESP_OK || (claw_lua_job_status_terminal(snapshot.status) && snapshot.status != CLAW_LUA_JOB_DONE);
    claw_lua_runtime_snapshot_free(&snapshot);
    return value ? claw_mcp_tool_result(value, failed) : NULL;
}

size_t claw_mcp_utf8_prefix(const char *text, size_t length)
{
    size_t complete = 0;
    while (complete < length) {
        unsigned char lead = (unsigned char)text[complete];
        size_t width = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 : lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
        if (!width || width > length - complete) {
            break;
        }
        for (size_t i = 1; i < width; ++i) {
            if (((unsigned char)text[complete + i] & 0xc0) != 0x80) {
                return complete;
            }
        }
        complete += width;
    }
    return complete;
}
