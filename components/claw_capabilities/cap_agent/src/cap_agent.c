/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_agent.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_service.h"
#include "claw_im_session_command.h"
#include "cJSON.h"
#include "claw_agent.h"
#include "claw_cap.h"
#include "claw_im_session.h"
#include "esp_err.h"
#include "esp_log.h"

static claw_im_session_handle_t s_im;
static claw_agent_service_handle_t s_service; // Borrowed during this migration batch.

#define CAP_AGENT_CAP_ID       "agent"
#define CAP_AGENT_LIST_RETRIES 3

typedef enum {
    CAP_AGENT_RPC_SESSION_CREATE,
    CAP_AGENT_RPC_SESSION_OPEN,
    CAP_AGENT_RPC_SESSION_LIST,
    CAP_AGENT_RPC_SESSION_SUBMIT,
    CAP_AGENT_RPC_SESSION_RESPOND,
    CAP_AGENT_RPC_SESSION_INPUT,
    CAP_AGENT_RPC_SESSION_INTERRUPT,
    CAP_AGENT_RPC_SESSION_CANCEL,
    CAP_AGENT_RPC_SESSION_CLOSE,
    CAP_AGENT_RPC_SESSION_DELETE,
    CAP_AGENT_RPC_SESSION_COMMAND,
} cap_agent_rpc_method_t;

typedef struct {
    cap_agent_rpc_method_t method;
    const char *method_name;
    uint32_t session_id;
    uint32_t request_id;
    claw_agent_session_persistence_t persistence;
    const char *text;
} cap_agent_rpc_request_t;

static const char s_agent_input_schema[] =
    "{\"type\":\"object\","
    "\"required\":[\"method\",\"args\"],"
    "\"properties\":{"
    "\"method\":{\"type\":\"string\",\"enum\":["
    "\"session.create\",\"session.open\",\"session.list\","
    "\"session.submit\",\"session.respond\",\"session.input\","
    "\"session.interrupt\",\"session.cancel\",\"session.close\","
    "\"session.delete\",\"session.command\"]},"
    "\"args\":{\"type\":\"object\"}},"
    "\"additionalProperties\":false}";

static bool cap_agent_str_empty(const char *value)
{
    return !value || !value[0];
}

static bool cap_agent_object_has_only(const cJSON *object,
                                      const char *const *allowed,
                                      size_t allowed_count)
{
    const cJSON *item;

    if (!cJSON_IsObject(object)) {
        return false;
    }
    cJSON_ArrayForEach(item, object) {
        bool found = false;

        if (!item->string) {
            return false;
        }
        for (size_t i = 0; i < allowed_count; i++) {
            if (strcmp(item->string, allowed[i]) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

static esp_err_t cap_agent_parse_u32_json(const cJSON *item, uint32_t *out)
{
    double value;
    uint32_t parsed;

    if (!cJSON_IsNumber(item) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    value = item->valuedouble;
    if (value < 1.0 || value > (double)UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    parsed = (uint32_t)value;
    if ((double)parsed != value) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = parsed;
    return ESP_OK;
}

static esp_err_t cap_agent_parse_u32_string(const char *value, uint32_t *out)
{
    char *end = NULL;
    unsigned long parsed;

    if (cap_agent_str_empty(value) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    errno = 0;
    parsed = strtoul(value, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' ||
            parsed == 0 || parsed > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (uint32_t)parsed;
    return ESP_OK;
}

static esp_err_t cap_agent_parse_session_id(
    const cJSON *args,
    const claw_cap_call_context_t *ctx,
    uint32_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(args, "session_id");

    if (item) {
        return cap_agent_parse_u32_json(item, out);
    }
    return ctx ? cap_agent_parse_u32_string(ctx->session_id, out) :
           ESP_ERR_INVALID_ARG;
}

static esp_err_t cap_agent_parse_request_id(
    const cJSON *args,
    const claw_cap_call_context_t *ctx,
    bool required,
    uint32_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(args, "request_id");

    *out = 0;
    if (item) {
        return cap_agent_parse_u32_json(item, out);
    }
    if (ctx && ctx->request_id != 0) {
        *out = ctx->request_id;
        return ESP_OK;
    }
    return required ? ESP_ERR_INVALID_ARG : ESP_OK;
}

static esp_err_t cap_agent_parse_persistence(
    const cJSON *args,
    claw_agent_session_persistence_t *out)
{
    const char *value = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(args, "persistence"));

    if (!value || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(value, "persistent") == 0) {
        *out = CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT;
        return ESP_OK;
    }
    if (strcmp(value, "ephemeral") == 0) {
        *out = CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL;
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t cap_agent_parse_text(const cJSON *args, const char **out)
{
    const char *text;

    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "text"));
    if (!text) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = text;
    return ESP_OK;
}

static esp_err_t cap_agent_parse_method(const char *method,
                                        cap_agent_rpc_method_t *out)
{
    if (!method || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(method, "session.create") == 0) {
        *out = CAP_AGENT_RPC_SESSION_CREATE;
    } else if (strcmp(method, "session.open") == 0) {
        *out = CAP_AGENT_RPC_SESSION_OPEN;
    } else if (strcmp(method, "session.list") == 0) {
        *out = CAP_AGENT_RPC_SESSION_LIST;
    } else if (strcmp(method, "session.submit") == 0) {
        *out = CAP_AGENT_RPC_SESSION_SUBMIT;
    } else if (strcmp(method, "session.respond") == 0) {
        *out = CAP_AGENT_RPC_SESSION_RESPOND;
    } else if (strcmp(method, "session.input") == 0) {
        *out = CAP_AGENT_RPC_SESSION_INPUT;
    } else if (strcmp(method, "session.interrupt") == 0) {
        *out = CAP_AGENT_RPC_SESSION_INTERRUPT;
    } else if (strcmp(method, "session.cancel") == 0) {
        *out = CAP_AGENT_RPC_SESSION_CANCEL;
    } else if (strcmp(method, "session.close") == 0) {
        *out = CAP_AGENT_RPC_SESSION_CLOSE;
    } else if (strcmp(method, "session.delete") == 0) {
        *out = CAP_AGENT_RPC_SESSION_DELETE;
    } else if (strcmp(method, "session.command") == 0) {
        *out = CAP_AGENT_RPC_SESSION_COMMAND;
    } else {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

static esp_err_t cap_agent_parse_request(
    const cJSON *root,
    const claw_cap_call_context_t *ctx,
    cap_agent_rpc_request_t *out)
{
    static const char *const root_fields[] = {"method", "args"};
    static const char *const no_fields[] = {NULL};
    static const char *const persistence_fields[] = {"persistence"};
    static const char *const session_fields[] = {"session_id"};
    static const char *const input_fields[] = {
        "session_id", "request_id", "text"
    };
    static const char *const command_fields[] = {"text"};
    const cJSON *args;
    const char *method;
    esp_err_t err;

    if (!out ||
            !cap_agent_object_has_only(root,
                                       root_fields,
                                       sizeof(root_fields) /
                                       sizeof(root_fields[0]))) {
        return ESP_ERR_INVALID_ARG;
    }
    method = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(root, "method"));
    args = cJSON_GetObjectItemCaseSensitive(root, "args");
    if (!method || !cJSON_IsObject(args)) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));
    out->method_name = method;
    err = cap_agent_parse_method(method, &out->method);
    if (err != ESP_OK) {
        return err;
    }

    switch (out->method) {
    case CAP_AGENT_RPC_SESSION_CREATE:
        if (!cap_agent_object_has_only(args,
                                       persistence_fields,
                                       sizeof(persistence_fields) /
                                       sizeof(persistence_fields[0]))) {
            return ESP_ERR_INVALID_ARG;
        }
        return cap_agent_parse_persistence(args, &out->persistence);
    case CAP_AGENT_RPC_SESSION_LIST:
        return cap_agent_object_has_only(args, no_fields, 0) ?
               ESP_OK : ESP_ERR_INVALID_ARG;
    case CAP_AGENT_RPC_SESSION_OPEN:
    case CAP_AGENT_RPC_SESSION_INTERRUPT:
    case CAP_AGENT_RPC_SESSION_CANCEL:
    case CAP_AGENT_RPC_SESSION_CLOSE:
    case CAP_AGENT_RPC_SESSION_DELETE:
        if (!cap_agent_object_has_only(args,
                                       session_fields,
                                       sizeof(session_fields) /
                                       sizeof(session_fields[0]))) {
            return ESP_ERR_INVALID_ARG;
        }
        return cap_agent_parse_session_id(args, ctx, &out->session_id);
    case CAP_AGENT_RPC_SESSION_SUBMIT:
        if (!cap_agent_object_has_only(args,
                                       input_fields,
                                       sizeof(input_fields) /
                                       sizeof(input_fields[0])) ||
                cap_agent_parse_session_id(args, ctx, &out->session_id) != ESP_OK ||
                cap_agent_parse_text(args, &out->text) != ESP_OK) {
            return ESP_ERR_INVALID_ARG;
        }
        return cJSON_GetObjectItemCaseSensitive(args, "request_id") ?
               ESP_ERR_INVALID_ARG : ESP_OK;
    case CAP_AGENT_RPC_SESSION_RESPOND:
        if (!cap_agent_object_has_only(args,
                                       input_fields,
                                       sizeof(input_fields) /
                                       sizeof(input_fields[0])) ||
                cap_agent_parse_session_id(args, ctx, &out->session_id) != ESP_OK ||
                cap_agent_parse_request_id(args,
                                           ctx,
                                           true,
                                           &out->request_id) != ESP_OK ||
                cap_agent_parse_text(args, &out->text) != ESP_OK) {
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    case CAP_AGENT_RPC_SESSION_INPUT:
        if (!cap_agent_object_has_only(args,
                                       input_fields,
                                       sizeof(input_fields) /
                                       sizeof(input_fields[0])) ||
                cap_agent_parse_session_id(args, ctx, &out->session_id) != ESP_OK ||
                cap_agent_parse_request_id(args,
                                           ctx,
                                           false,
                                           &out->request_id) != ESP_OK ||
                cap_agent_parse_text(args, &out->text) != ESP_OK) {
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    case CAP_AGENT_RPC_SESSION_COMMAND:
        if (!cap_agent_object_has_only(args,
                                       command_fields,
                                       sizeof(command_fields) /
                                       sizeof(command_fields[0]))) {
            return ESP_ERR_INVALID_ARG;
        }
        return cap_agent_parse_text(args, &out->text);
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
}

static esp_err_t cap_agent_write_json(cJSON *root,
                                      char *output,
                                      size_t output_size)
{
    char *json;
    size_t json_size;

    if (!root || !output || output_size == 0) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    json_size = strlen(json) + 1;
    if (json_size > output_size) {
        output[0] = '\0';
        free(json);
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(output, json, json_size);
    free(json);
    return ESP_OK;
}

static cJSON *cap_agent_result_root(const char *method)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *result = cJSON_CreateObject();

    if (!root || !result ||
            !cJSON_AddBoolToObject(root, "ok", true) ||
            !cJSON_AddStringToObject(root, "method", method)) {
        cJSON_Delete(root);
        cJSON_Delete(result);
        return NULL;
    }
    cJSON_AddItemToObject(root, "result", result);
    return root;
}

static cJSON *cap_agent_result_object(cJSON *root)
{
    return root ? cJSON_GetObjectItemCaseSensitive(root, "result") : NULL;
}

static void cap_agent_write_error(char *output,
                                  size_t output_size,
                                  const char *method,
                                  esp_err_t err,
                                  const char *message)
{
    cJSON *root;
    cJSON *error;

    if (!output || output_size == 0) {
        return;
    }
    root = cJSON_CreateObject();
    error = cJSON_CreateObject();
    if (!root || !error ||
            !cJSON_AddBoolToObject(root, "ok", false) ||
            !cJSON_AddStringToObject(root, "method", method ? method : "") ||
            !cJSON_AddNumberToObject(error, "code", (double)err) ||
            !cJSON_AddStringToObject(error, "name", esp_err_to_name(err)) ||
            !cJSON_AddStringToObject(error,
                                    "message",
                                    message ? message : esp_err_to_name(err))) {
        cJSON_Delete(root);
        cJSON_Delete(error);
        snprintf(output, output_size, "{\"ok\":false,\"code\":%d}", (int)err);
        return;
    }
    cJSON_AddItemToObject(root, "error", error);
    if (cap_agent_write_json(root, output, output_size) != ESP_OK) {
        snprintf(output, output_size, "{\"ok\":false,\"code\":%d}", (int)err);
    }
}

static esp_err_t cap_agent_execute_rpc(const cap_agent_rpc_request_t *r,
    const claw_cap_call_context_t *old, char *output, size_t output_size)
{
    if (!old || (old->caller != CLAW_CAP_CALLER_SYSTEM && old->caller != CLAW_CAP_CALLER_CONSOLE)) return ESP_ERR_NOT_ALLOWED;
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_SERVICE, .principal = "legacy-router",
        .channel = old->target_channel && old->target_channel[0] ? old->target_channel : old->channel,
        .chat_id = old->target_chat_id && old->target_chat_id[0] ? old->target_chat_id : old->chat_id,
        .correlation_id = old->correlation_id};
    if (r->method == CAP_AGENT_RPC_SESSION_COMMAND) {
        char *message = malloc(CLAW_IM_SESSION_COMMAND_BYTES);
        if (!message) return ESP_ERR_NO_MEM;
        esp_err_t err = claw_im_session_command(s_im, &ctx, r->text, message, CLAW_IM_SESSION_COMMAND_BYTES);
        if (err == ESP_OK) {
            if (strlen(message) >= output_size) err = ESP_ERR_INVALID_SIZE;
            else memcpy(output, message, strlen(message) + 1);
        }
        free(message);
        return err;
    }
    uint32_t id = r->session_id;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    switch (r->method) {
    case CAP_AGENT_RPC_SESSION_CREATE: err = claw_agent_service_session_create(s_service, &ctx, r->persistence, &id); break;
    case CAP_AGENT_RPC_SESSION_OPEN: err = claw_agent_service_session_open(s_service, &ctx, id); break;
    case CAP_AGENT_RPC_SESSION_LIST: err = ESP_OK; break;
    case CAP_AGENT_RPC_SESSION_SUBMIT: err = claw_agent_service_session_submit(s_service, &ctx, id, r->text); break;
    case CAP_AGENT_RPC_SESSION_INPUT: err = claw_agent_service_session_input(s_service, &ctx, id, r->request_id, r->text); break;
    case CAP_AGENT_RPC_SESSION_RESPOND: err = claw_agent_service_session_respond(s_service, &ctx, id, r->request_id, r->text); break;
    case CAP_AGENT_RPC_SESSION_INTERRUPT: err = claw_agent_service_session_interrupt(s_service, &ctx, id); break;
    case CAP_AGENT_RPC_SESSION_CANCEL: err = claw_agent_service_session_cancel(s_service, &ctx, id); break;
    case CAP_AGENT_RPC_SESSION_CLOSE: err = claw_agent_service_session_close(s_service, &ctx, id); break;
    case CAP_AGENT_RPC_SESSION_DELETE: err = claw_agent_service_session_delete(s_service, &ctx, id); break;
    default: break;
    }
    if (err != ESP_OK) return err;
    cJSON *root = cap_agent_result_root(r->method_name), *result = cap_agent_result_object(root);
    if (!root || !result) { cJSON_Delete(root); return ESP_ERR_NO_MEM; }
    if (r->method == CAP_AGENT_RPC_SESSION_LIST) {
        uint32_t *ids = calloc(512, sizeof(*ids));
        size_t count = 0;
        err = ids ? claw_agent_service_session_list(s_service, &ctx, ids, 512, &count) : ESP_ERR_NO_MEM;
        cJSON *list = err == ESP_OK ? cJSON_AddArrayToObject(result, "sessions") : NULL;
        if (err == ESP_OK && !list) err = ESP_ERR_NO_MEM;
        for (size_t i = 0; err == ESP_OK && i < count; ++i) {
            cJSON *item = cJSON_CreateNumber(ids[i]);
            if (!item) err = ESP_ERR_NO_MEM; else cJSON_AddItemToArray(list, item);
        }
        free(ids);
    } else if (!cJSON_AddNumberToObject(result, "session_id", id) || !cJSON_AddBoolToObject(result, "accepted", true)) err = ESP_ERR_NO_MEM;
    if (err != ESP_OK) { cJSON_Delete(root); return err; }
    return cap_agent_write_json(root, output, output_size);
}

static esp_err_t cap_agent_execute(const char *input_json,
                                   const claw_cap_call_context_t *ctx,
                                   char *output,
                                   size_t output_size)
{
    cap_agent_rpc_request_t request = {0};
    cJSON *root;
    esp_err_t err;

    if (!input_json || !output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    output[0] = '\0';
    root = cJSON_Parse(input_json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        cap_agent_write_error(output,
                              output_size,
                              NULL,
                              ESP_ERR_INVALID_ARG,
                              "expected an Agent RPC object");
        return ESP_ERR_INVALID_ARG;
    }
    err = cap_agent_parse_request(root, ctx, &request);
    if (err == ESP_OK) {
        err = cap_agent_execute_rpc(&request, ctx, output, output_size);
    }
    if (err != ESP_OK && output[0] == '\0') {
        cap_agent_write_error(output,
                              output_size,
                              request.method_name,
                              err,
                              esp_err_to_name(err));
    }
    cJSON_Delete(root);
    return err;
}

/* System-only RPC endpoint. AgentSystem lifecycle and API credentials remain
 * application-owned; Session methods are the C-system integration surface. */
static const claw_cap_descriptor_t s_agent_descriptors[] = {
    {
        .id = CAP_AGENT_CAP_ID,
        .name = CAP_AGENT_CAP_ID,
        .family = "agent",
        .description = "RPC adapter for claw_agent.h Session APIs.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_EMITS_EVENTS,
        .input_schema_json = s_agent_input_schema,
        .execute = cap_agent_execute,
    },
};

static const claw_cap_group_t s_agent_group = {
    .group_id = "cap_agent",
    .descriptors = s_agent_descriptors,
    .descriptor_count = sizeof(s_agent_descriptors) /
                        sizeof(s_agent_descriptors[0]),
};

esp_err_t cap_agent_register_group(claw_agent_service_handle_t service, claw_im_session_handle_t im)
{
    if (!service || !im) return ESP_ERR_INVALID_ARG;
    s_im = im;
    s_service = service;
    if (claw_cap_group_exists(s_agent_group.group_id)) {
        return ESP_OK;
    }
    return claw_cap_register_group(&s_agent_group);
}
