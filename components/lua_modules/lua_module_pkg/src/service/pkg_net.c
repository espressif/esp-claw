/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "freertos/task.h"

#define PKG_FETCH_ATTEMPTS     3
#define PKG_BACKOFF_BASE_MS    1000
#define PKG_BACKOFF_SLICE_MS   100
#define PKG_QUERY_TEXT_MAX     128
#define PKG_QUERY_MAX_PAGE     1000
#define PKG_HTTP_OK_MIN        200
#define PKG_HTTP_OK_MAX        299
#define PKG_HTTP_TOO_MANY      429
#define PKG_HTTP_SERVER_ERROR  500

static const char *TAG = "claw_pkg";

bool pkg_status_retryable(int status)
{
    return status == PKG_HTTP_TOO_MANY || status >= PKG_HTTP_SERVER_ERROR;
}

bool pkg_backoff(claw_pkg_handle_t pkg, pkg_job_t *job, unsigned attempt)
{
    uint32_t remaining = PKG_BACKOFF_BASE_MS << (attempt < 4 ? attempt : 4);
    while (remaining && !pkg_should_stop(pkg, job)) {
        uint32_t slice = remaining < PKG_BACKOFF_SLICE_MS ? remaining : PKG_BACKOFF_SLICE_MS;
        vTaskDelay(pdMS_TO_TICKS(slice));
        remaining -= slice;
    }
    return !pkg_should_stop(pkg, job);
}

void pkg_fail_transfer(pkg_outcome_t *outcome, esp_err_t err, int status)
{
    if (err == ESP_ERR_NO_MEM) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
    } else if (err == ESP_ERR_INVALID_SIZE) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "response too large");
    } else if (err != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NETWORK, "%s", esp_err_to_name(err));
    } else if (status == PKG_HTTP_NOT_FOUND) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NOT_FOUND, "not published");
    } else {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "HTTP %d", status);
    }
}

bool pkg_is_sha256_hex(const char *text)
{
    if (!text || strlen(text) != CLAW_BUNDLE_SHA256_HEX_LEN) {
        return false;
    }
    for (const char *c = text; *c; ++c) {
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) {
            return false;
        }
    }
    return true;
}

/* --- Memory fetch --- */

typedef struct {
    claw_pkg_handle_t pkg;
    pkg_job_t *job;
    char *body;
    size_t length;
    size_t capacity;
    size_t max_bytes;
    int status;
} memory_sink_t;

static bool status_ok(int status)
{
    return status >= PKG_HTTP_OK_MIN && status <= PKG_HTTP_OK_MAX;
}

static esp_err_t memory_begin(void *ctx, int status, int64_t content_length)
{
    memory_sink_t *sink = ctx;
    sink->status = status;
    sink->length = 0;
    return status_ok(status) && content_length > (int64_t)sink->max_bytes ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static esp_err_t memory_data(void *ctx, const void *data, size_t length)
{
    memory_sink_t *sink = ctx;
    if (pkg_should_stop(sink->pkg, sink->job)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (length > sink->max_bytes - sink->length) {
        if (!status_ok(sink->status)) {
            length = sink->max_bytes - sink->length; // Only the head of an error body matters.
        } else {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    if (sink->length + length + 1 > sink->capacity) {
        size_t capacity = sink->capacity ? sink->capacity : 4096;
        while (capacity < sink->length + length + 1) {
            capacity *= 2;
        }
        char *grown = realloc(sink->body, capacity);
        if (!grown) {
            return ESP_ERR_NO_MEM;
        }
        sink->body = grown;
        sink->capacity = capacity;
    }
    memcpy(sink->body + sink->length, data, length);
    sink->length += length;
    sink->body[sink->length] = '\0';
    return ESP_OK;
}

esp_err_t pkg_request(claw_pkg_handle_t pkg, pkg_job_t *job, const claw_pkg_request_t *request, size_t max_bytes,
                      char **out_body, size_t *out_length, int *out_status)
{
    *out_body = NULL;
    *out_length = 0;
    *out_status = 0;
    memory_sink_t state = {.pkg = pkg, .job = job, .max_bytes = max_bytes};
    const claw_pkg_sink_t sink = {.begin = memory_begin, .data = memory_data, .ctx = &state};
    // Only GETs are idempotent; other methods run once and the caller decides how to recover.
    const unsigned attempts = request->method == CLAW_PKG_METHOD_GET ? PKG_FETCH_ATTEMPTS : 1;
    esp_err_t err = ESP_FAIL;
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        if (attempt && !pkg_backoff(pkg, job, attempt - 1)) {
            break;
        }
        state.status = 0;
        state.length = 0;
        err = pkg->transport.perform(pkg->transport.ctx, request, &sink);
        if (pkg_should_stop(pkg, job) || err == ESP_ERR_NO_MEM || err == ESP_ERR_INVALID_SIZE) {
            break;
        }
        if (err == ESP_OK && !pkg_status_retryable(state.status)) {
            break;
        }
    }
    if (err == ESP_OK && !state.body) {
        state.body = calloc(1, 1);
        err = state.body ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        if (state.body) {
            pkg_wipe(state.body, state.capacity);
        }
        free(state.body);
        return err;
    }
    *out_body = state.body;
    *out_length = state.length;
    *out_status = state.status;
    return ESP_OK;
}

esp_err_t pkg_fetch(claw_pkg_handle_t pkg, pkg_job_t *job, const char *url, size_t max_bytes, char **out_body,
                    size_t *out_length, int *out_status)
{
    const claw_pkg_request_t request = {.method = CLAW_PKG_METHOD_GET, .url = url};
    esp_err_t err = pkg_request(pkg, job, &request, max_bytes, out_body, out_length, out_status);
    if (err == ESP_OK && !status_ok(*out_status)) {
        free(*out_body);
        *out_body = NULL;
        *out_length = 0;
    }
    return err;
}

/* --- URLs --- */

esp_err_t pkg_package_url(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id, char *url, size_t size)
{
    int length = snprintf(url, size, "%s/api/v1/packages/%s/%s", pkg->server_url, claw_pkg_kind_name(kind), id);
    return length > 0 && (size_t)length < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static bool append(char **text, size_t *length, size_t *capacity, const char *data, size_t size)
{
    if (*length + size + 1 > *capacity) {
        size_t next = (*length + size + 1) * 2;
        char *grown = realloc(*text, next);
        if (!grown) {
            return false;
        }
        *text = grown;
        *capacity = next;
    }
    memcpy(*text + *length, data, size);
    *length += size;
    (*text)[*length] = '\0';
    return true;
}

static bool append_param(char **text, size_t *length, size_t *capacity, const char *name, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    if (!value || !value[0]) {
        return true;
    }
    bool ok = (!*length || append(text, length, capacity, "&", 1)) &&
              append(text, length, capacity, name, strlen(name)) && append(text, length, capacity, "=", 1);
    for (const unsigned char *c = (const unsigned char *)value; ok && *c; ++c) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' ||
                *c == '_' || *c == '.' || *c == '~') {
            ok = append(text, length, capacity, (const char *)c, 1);
        } else {
            const char escaped[3] = {'%', hex[*c >> 4], hex[*c & 0x0F]};
            ok = append(text, length, capacity, escaped, sizeof(escaped));
        }
    }
    return ok;
}

esp_err_t pkg_query_string(const claw_pkg_query_t *query, char **out)
{
    *out = NULL;
    const char *texts[] = {query->q, query->category, query->lang};
    for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); ++i) {
        ESP_RETURN_ON_FALSE(!texts[i] || strlen(texts[i]) <= PKG_QUERY_TEXT_MAX, ESP_ERR_INVALID_ARG, TAG,
                            "query text too long");
    }
    ESP_RETURN_ON_FALSE(query->page <= PKG_QUERY_MAX_PAGE, ESP_ERR_INVALID_ARG, TAG, "page out of range");
    char page[12];
    snprintf(page, sizeof(page), "%u", (unsigned)(query->page ? query->page : 1));
    char *text = NULL;
    size_t length = 0, capacity = 0;
    bool ok = append_param(&text, &length, &capacity, "kind", claw_pkg_kind_name(query->kind)) &&
              append_param(&text, &length, &capacity, "page", page) &&
              append_param(&text, &length, &capacity, "q", query->q) &&
              append_param(&text, &length, &capacity, "category", query->category) &&
              append_param(&text, &length, &capacity, "lang", query->lang);
    if (!ok) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    *out = text;
    return ESP_OK;
}
