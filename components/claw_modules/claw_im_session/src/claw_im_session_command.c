/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_session_internal.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_service.h"
#include "claw_agent.h"
#include "claw_im_session.h"
#include "esp_log.h"

static const char *TAG = "claw_im_session";

#define CLAW_IM_SESSION_LIST_RETRIES 3

static const char s_session_command_usage[] = "Usage:\n"
                                              "/session new             Create and switch to a persistent session\n"
                                              "/session list            List global numeric sessions\n"
                                              "/session switch <id>     Switch this chat to a session\n"
                                              "/session delete <id>     Delete a non-current session\n"
                                              "\n"
                                              "<id> is the global numeric AgentSystem session id.";

typedef enum {
    CLAW_IM_SESSION_COMMAND_NEW,
    CLAW_IM_SESSION_COMMAND_LIST,
    CLAW_IM_SESSION_COMMAND_SWITCH,
    CLAW_IM_SESSION_COMMAND_DELETE,
} claw_im_session_command_kind_t;

typedef struct {
    claw_im_session_command_kind_t kind;
    uint32_t session_id;
} claw_im_session_command_t;

static bool claw_im_session_is_ascii_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

static const char *claw_im_session_skip_ascii_space(const char *text)
{
    if (!text) {
        return "";
    }
    while (*text && claw_im_session_is_ascii_space(*text)) {
        text++;
    }
    return text;
}

static void claw_im_session_write(char *output, size_t output_size, const char *message)
{
    if (output && output_size > 0) {
        snprintf(output, output_size, "%s", message ? message : "");
    }
}

static void claw_im_session_write_format(char *output, size_t output_size, const char *format, ...)
{
    va_list args;

    if (!output || output_size == 0 || !format) {
        return;
    }
    va_start(args, format);
    vsnprintf(output, output_size, format, args);
    va_end(args);
}

static esp_err_t claw_im_session_append(char *output, size_t output_size, size_t *offset, const char *format, ...)
{
    va_list args;
    int written;

    if (!output || output_size == 0 || !offset || *offset >= output_size) {
        return ESP_ERR_INVALID_ARG;
    }
    va_start(args, format);
    written = vsnprintf(output + *offset, output_size - *offset, format, args);
    va_end(args);
    if (written < 0) {
        return ESP_FAIL;
    }
    if ((size_t)written >= output_size - *offset) {
        *offset = output_size - 1;
        return ESP_ERR_INVALID_SIZE;
    }
    *offset += (size_t)written;
    return ESP_OK;
}

static esp_err_t claw_im_session_read_token(const char **cursor, char *token, size_t token_size, bool *out_has_token)
{
    const char *start;
    size_t length = 0;

    if (!cursor || !*cursor || !token || token_size == 0 || !out_has_token) {
        return ESP_ERR_INVALID_ARG;
    }
    token[0] = '\0';
    *out_has_token = false;
    start = claw_im_session_skip_ascii_space(*cursor);
    while (start[length] && !claw_im_session_is_ascii_space(start[length])) {
        length++;
    }
    if (length == 0) {
        *cursor = start;
        return ESP_OK;
    }
    if (length >= token_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(token, start, length);
    token[length] = '\0';
    *cursor = start + length;
    *out_has_token = true;
    return ESP_OK;
}

static esp_err_t claw_im_session_parse_id(const char *token, uint32_t *out_session_id)
{
    uint32_t value = 0;

    if (!token || !token[0] || !out_session_id) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const char *cursor = token; *cursor; cursor++) {
        uint32_t digit;

        if (*cursor < '0' || *cursor > '9') {
            return ESP_ERR_INVALID_ARG;
        }
        digit = (uint32_t)(*cursor - '0');
        if (value > (UINT32_MAX - digit) / 10U) {
            return ESP_ERR_INVALID_ARG;
        }
        value = value * 10U + digit;
    }
    if (value == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_session_id = value;
    return ESP_OK;
}

static esp_err_t claw_im_session_parse_command(const char *command_text, claw_im_session_command_t *out_command)
{
    const char *cursor = command_text;
    char operation[8];
    char argument[16];
    char extra[2];
    bool has_operation;
    bool has_argument;
    bool has_extra;
    esp_err_t err;

    if (!out_command) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_command, 0, sizeof(*out_command));
    err = claw_im_session_read_token(&cursor, operation, sizeof(operation), &has_operation);
    if (err != ESP_OK || !has_operation) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_im_session_read_token(&cursor, argument, sizeof(argument), &has_argument);
    if (err != ESP_OK) {
        return err;
    }
    err = claw_im_session_read_token(&cursor, extra, sizeof(extra), &has_extra);
    if (err != ESP_OK || has_extra) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(operation, "new") == 0) {
        out_command->kind = CLAW_IM_SESSION_COMMAND_NEW;
        return has_argument ? ESP_ERR_INVALID_ARG : ESP_OK;
    }
    if (strcmp(operation, "list") == 0) {
        out_command->kind = CLAW_IM_SESSION_COMMAND_LIST;
        return has_argument ? ESP_ERR_INVALID_ARG : ESP_OK;
    }
    if (strcmp(operation, "switch") == 0) {
        out_command->kind = CLAW_IM_SESSION_COMMAND_SWITCH;
    } else if (strcmp(operation, "delete") == 0) {
        out_command->kind = CLAW_IM_SESSION_COMMAND_DELETE;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    return has_argument ? claw_im_session_parse_id(argument, &out_command->session_id) : ESP_ERR_INVALID_ARG;
}

static esp_err_t claw_im_session_load_ids(claw_agent_service_handle_t service, const claw_execution_context_t *ctx,
                                          uint32_t **out_ids, size_t *out_count)
{
    esp_err_t err = ESP_ERR_INVALID_SIZE;

    if (!out_ids || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_ids = NULL;
    *out_count = 0;
    for (size_t attempt = 0; attempt < CLAW_IM_SESSION_LIST_RETRIES; attempt++) {
        uint32_t *ids = NULL;
        size_t count = 0;

        err = claw_agent_service_session_list(service, ctx, NULL, 0, &count);
        if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE) {
            return err;
        }
        if (count == 0) {
            return ESP_OK;
        }
        if (count > 512) {
            return ESP_ERR_INVALID_SIZE;
        }
        ids = calloc(count, sizeof(*ids));
        if (!ids) {
            return ESP_ERR_NO_MEM;
        }
        err = claw_agent_service_session_list(service, ctx, ids, count, &count);
        if (err == ESP_OK) {
            *out_ids = ids;
            *out_count = count;
            return ESP_OK;
        }
        free(ids);
        if (err != ESP_ERR_INVALID_SIZE) {
            return err;
        }
    }
    return err;
}

static bool claw_im_session_contains(const uint32_t *ids, size_t count, uint32_t session_id)
{
    for (size_t i = 0; i < count; i++) {
        if (ids[i] == session_id) {
            return true;
        }
    }
    return false;
}

static esp_err_t claw_im_session_get_current(claw_im_session_handle_t session, const claw_execution_context_t *ctx,
                                             uint32_t *out_session_id)
{
    esp_err_t err = claw_im_session_get_selected(session, ctx->channel, ctx->chat_id, out_session_id);

    if (err == ESP_ERR_NOT_FOUND) {
        *out_session_id = 0;
        return ESP_OK;
    }
    return err;
}

static esp_err_t claw_im_session_select_open(claw_im_session_handle_t session, claw_agent_service_handle_t service,
                                             const claw_execution_context_t *ctx, uint32_t session_id)
{
    esp_err_t err = claw_agent_service_session_open(service, ctx, session_id);
    if (err != ESP_OK)
        return err;
    err = claw_im_session_select(session, ctx->channel, ctx->chat_id, session_id);
    if (err != ESP_OK) {
        return err;
    }
    return claw_im_session_mark_open(session, session_id);
}

static esp_err_t claw_im_session_create_and_select(claw_im_session_handle_t session,
                                                   claw_agent_service_handle_t service,
                                                   const claw_execution_context_t *ctx, uint32_t *out_session_id)
{
    uint32_t session_id;
    esp_err_t err =
        claw_agent_service_session_create(service, ctx, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &session_id);

    if (err != ESP_OK) {
        return err;
    }
    *out_session_id = session_id;
    err = claw_im_session_select_open(session, service, ctx, session_id);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "created session=%" PRIu32 " but failed to select it: %s", session_id, esp_err_to_name(err));
        (void)claw_agent_service_session_delete(service, ctx, session_id);
        return err;
    }
    return ESP_OK;
}

static esp_err_t claw_im_session_write_list(claw_im_session_handle_t session, claw_agent_service_handle_t service,
                                            const claw_execution_context_t *ctx, char *output, size_t output_size)
{
    uint32_t *ids = NULL;
    uint32_t current = 0;
    size_t count = 0;
    size_t offset = 0;
    esp_err_t err;

    err = claw_im_session_load_ids(service, ctx, &ids, &count);
    if (err != ESP_OK) {
        return err;
    }
    err = claw_im_session_get_current(session, ctx, &current);
    if (err != ESP_OK) {
        free(ids);
        return err;
    }
    err = claw_im_session_append(output, output_size, &offset, "Sessions:");
    if (err == ESP_OK && count == 0) {
        err = claw_im_session_append(output, output_size, &offset, " none");
    }
    for (size_t i = 0; err == ESP_OK && i < count; i++) {
        err = claw_im_session_append(output, output_size, &offset, "\n* %" PRIu32 "%s", ids[i],
                                     ids[i] == current ? " (current)" : "");
    }
    free(ids);
    return err;
}

static bool claw_im_session_context_valid(const claw_execution_context_t *ctx)
{
    return ctx && ctx->channel && ctx->channel[0] && ctx->chat_id && ctx->chat_id[0];
}

static void claw_im_session_write_failure(const char *operation, uint32_t session_id, esp_err_t err, char *output,
                                          size_t output_size)
{
    ESP_LOGW(TAG, "%s session=%" PRIu32 " failed: %s", operation, session_id, esp_err_to_name(err));
    if (err == ESP_ERR_NOT_FOUND && session_id != 0) {
        claw_im_session_write_format(
            output, output_size, "Cannot %s session %" PRIu32 ": no such session. Send /session list to list sessions.",
            operation, session_id);
    } else {
        claw_im_session_write_format(output, output_size, "Session command failed: cannot %s session (%s).", operation,
                                     esp_err_to_name(err));
    }
}

static esp_err_t claw_im_session_run_command(claw_im_session_handle_t session, claw_agent_service_handle_t service,
                                             const claw_execution_context_t *ctx,
                                             const claw_im_session_command_t *command, char *output, size_t output_size)
{
    uint32_t *ids = NULL;
    uint32_t current = 0;
    uint32_t session_id = command->session_id;
    size_t count = 0;
    esp_err_t err;

    if (!claw_im_session_context_valid(ctx)) {
        claw_im_session_write(output, output_size, "Session command failed: missing chat context.");
        return ESP_OK;
    }

    switch (command->kind) {
    case CLAW_IM_SESSION_COMMAND_NEW:
        err = claw_im_session_create_and_select(session, service, ctx, &session_id);
        if (err == ESP_OK) {
            claw_im_session_write_format(output, output_size, "Started a new session: %" PRIu32, session_id);
        } else {
            claw_im_session_write_failure("create", session_id, err, output, output_size);
        }
        return ESP_OK;
    case CLAW_IM_SESSION_COMMAND_LIST:
        err = claw_im_session_write_list(session, service, ctx, output, output_size);
        if (err != ESP_OK) {
            claw_im_session_write_failure("list", 0, err, output, output_size);
        }
        return ESP_OK;
    case CLAW_IM_SESSION_COMMAND_SWITCH:
        err = claw_im_session_load_ids(service, ctx, &ids, &count);
        if (err == ESP_OK && !claw_im_session_contains(ids, count, session_id)) {
            err = ESP_ERR_NOT_FOUND;
        }
        free(ids);
        if (err == ESP_OK) {
            err = claw_im_session_select_open(session, service, ctx, session_id);
        }
        if (err == ESP_OK) {
            claw_im_session_write_format(output, output_size, "Switched to session: %" PRIu32, session_id);
        } else {
            claw_im_session_write_failure("switch to", session_id, err, output, output_size);
        }
        return ESP_OK;
    case CLAW_IM_SESSION_COMMAND_DELETE:
        err = claw_im_session_get_current(session, ctx, &current);
        if (err == ESP_OK && current == session_id) {
            claw_im_session_write_format(
                output, output_size, "Cannot delete the current session %" PRIu32 ". Switch to another session first.",
                session_id);
            return ESP_OK;
        }
        if (err == ESP_OK) {
            err = claw_agent_service_session_delete(service, ctx, session_id);
        }
        if (err == ESP_OK) {
            claw_im_session_write_format(output, output_size, "Deleted session: %" PRIu32, session_id);
        } else {
            claw_im_session_write_failure("delete", session_id, err, output, output_size);
        }
        return ESP_OK;
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

bool claw_im_session_command_matches(const char *message)
{
    static const char prefix[] = "/session";
    const char *trimmed = claw_im_session_skip_ascii_space(message);
    const char *remainder;

    if (strncmp(trimmed, prefix, sizeof(prefix) - 1) != 0) {
        return false;
    }
    remainder = trimmed + sizeof(prefix) - 1;
    return *remainder == '\0' || claw_im_session_is_ascii_space(*remainder);
}

esp_err_t claw_im_session_command_run(claw_im_session_handle_t session, claw_agent_service_handle_t service,
                                      const claw_execution_context_t *ctx, const char *message, char *output,
                                      size_t output_size)
{
    static const char prefix[] = "/session";
    const char *command_text;
    claw_im_session_command_t command;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    output[0] = '\0';
    if (!service || !ctx ||
        (ctx->source != CLAW_EXECUTION_ROUTER && ctx->source != CLAW_EXECUTION_SERVICE &&
         ctx->source != CLAW_EXECUTION_CONSOLE))
        return ESP_ERR_NOT_ALLOWED;
    if (!claw_im_session_command_matches(message)) {
        return ESP_ERR_INVALID_ARG;
    }
    command_text = claw_im_session_skip_ascii_space(message) + sizeof(prefix) - 1;
    command_text = claw_im_session_skip_ascii_space(command_text);
    if (claw_im_session_parse_command(command_text, &command) != ESP_OK) {
        claw_im_session_write(output, output_size, s_session_command_usage);
        return ESP_OK;
    }
    return claw_im_session_run_command(session, service, ctx, &command, output, output_size);
}
