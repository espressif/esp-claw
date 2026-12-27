/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "claw_event_router.h"
#include "esp_log.h"
#if CONFIG_APP_SCHEDULER
#include "claw_scheduler.h"
#include "claw_service_ref.h"
#endif

#define RULES_URI "/api/automation/rules"
#define SCHEDULES_URI "/api/automation/schedules"
// The router enforces its configured document limit; this only bounds the HTTP copy.
#define RULES_BODY_MAX_BYTES (128 * 1024)
#define SCHEDULE_BODY_MAX_BYTES (16 * 1024)
#define REVISION_TEXT_LEN 24
#define RESPONSE_PREFIX_LEN 96
#define SCHEDULE_ACTION_LEN 16

static const char *TAG = "http_automation";

static esp_err_t automation_error(httpd_req_t *req, esp_err_t err, const char *conflict_code)
{
    const char *status = "500 Internal Server Error", *code = "storage_error";
    switch (err) {
    case ESP_ERR_INVALID_ARG: status = "400 Bad Request"; code = "invalid_request"; break;
    case ESP_ERR_NOT_FOUND: status = "404 Not Found"; code = "not_found"; break;
    case ESP_ERR_INVALID_STATE: status = "409 Conflict"; code = conflict_code; break;
    case ESP_ERR_INVALID_SIZE: status = "413 Content Too Large"; code = "too_large"; break;
    case ESP_ERR_NOT_SUPPORTED: status = "503 Service Unavailable"; code = "scheduler_disabled"; break;
    case ESP_ERR_NO_MEM:
    case ESP_ERR_TIMEOUT: status = "503 Service Unavailable"; code = "busy_or_full"; break;
    default: break;
    }
    ESP_LOGW(TAG, "%s: %s", req->uri, esp_err_to_name(err));
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddStringToObject(body, "error", code);
    cJSON_AddStringToObject(body, "message", esp_err_to_name(err));
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, body);
}

// Sends prefix + owned JSON text + "}" without re-parsing the service output.
static esp_err_t send_wrapped_json(httpd_req_t *req, const char *prefix, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    esp_err_t err = httpd_resp_send_chunk(req, prefix, HTTPD_RESP_USE_STRLEN);
    if (err == ESP_OK && json) {
        err = httpd_resp_send_chunk(req, json, HTTPD_RESP_USE_STRLEN);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, "}", 1);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t parse_revision(httpd_req_t *req, uint64_t *out)
{
    char text[REVISION_TEXT_LEN] = {0};
    if (http_server_query_get(req, "revision", text, sizeof(text)) != ESP_OK || !text[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9') {
            return ESP_ERR_INVALID_ARG;
        }
    }
    char *end = NULL;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno || *end || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = value;
    return ESP_OK;
}

static esp_err_t rules_get_handler(httpd_req_t *req)
{
    char *rules = NULL;
    uint64_t revision = 0;
    esp_err_t err = claw_event_router_read_rules(http_server_runtime()->router, &rules, &revision);
    if (err != ESP_OK) {
        return automation_error(req, err, "rules_unavailable");
    }
    char prefix[RESPONSE_PREFIX_LEN];
    snprintf(prefix, sizeof(prefix), "{\"revision\":\"%" PRIu64 "\",\"rules\":", revision);
    err = send_wrapped_json(req, prefix, rules);
    claw_event_router_free_buffer(rules);
    return err;
}

// Whole-document compare-and-swap: the router validates, persists and swaps the ordered rules.
static esp_err_t rules_put_handler(httpd_req_t *req)
{
    uint64_t expected = 0, revision = 0;
    char *body = NULL;
    esp_err_t err = parse_revision(req, &expected);
    if (err == ESP_OK) {
        err = http_server_read_body(req, RULES_BODY_MAX_BYTES, &body);
    }
    if (err == ESP_OK) {
        err = claw_event_router_replace_rules_json(http_server_runtime()->router, body, expected, &revision);
    }
    free(body);
    if (err != ESP_OK) {
        return automation_error(req, err, "revision_conflict");
    }
    char response[RESPONSE_PREFIX_LEN];
    snprintf(response, sizeof(response), "{\"revision\":\"%" PRIu64 "\"}", revision);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, response);
}

#if CONFIG_APP_SCHEDULER
typedef enum {
    SCHEDULE_OP_ADD,
    SCHEDULE_OP_UPDATE,
    SCHEDULE_OP_REMOVE,
    SCHEDULE_OP_ENABLE,
    SCHEDULE_OP_DISABLE,
    SCHEDULE_OP_PAUSE,
    SCHEDULE_OP_RESUME,
    SCHEDULE_OP_TRIGGER,
} schedule_op_t;

static const struct {
    const char *name;
    schedule_op_t op;
} s_schedule_actions[] = {
    {"enable", SCHEDULE_OP_ENABLE}, {"disable", SCHEDULE_OP_DISABLE}, {"pause", SCHEDULE_OP_PAUSE},
    {"resume", SCHEDULE_OP_RESUME}, {"trigger", SCHEDULE_OP_TRIGGER},
};

// The scheduler may be disabled at runtime; a NULL borrow maps to ESP_ERR_NOT_SUPPORTED.
static esp_err_t schedule_apply(schedule_op_t op, const char *id, const claw_scheduler_item_t *item)
{
    claw_service_ref_handle_t ref = http_server_runtime()->scheduler;
    claw_scheduler_handle_t scheduler = ref ? claw_service_ref_acquire(ref) : NULL;
    if (!scheduler) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err;
    switch (op) {
    case SCHEDULE_OP_ADD: err = claw_scheduler_add(scheduler, item); break;
    case SCHEDULE_OP_UPDATE: err = claw_scheduler_update(scheduler, item); break;
    case SCHEDULE_OP_REMOVE: err = claw_scheduler_remove(scheduler, id); break;
    case SCHEDULE_OP_ENABLE: err = claw_scheduler_enable(scheduler, id, true); break;
    case SCHEDULE_OP_DISABLE: err = claw_scheduler_enable(scheduler, id, false); break;
    case SCHEDULE_OP_PAUSE: err = claw_scheduler_pause(scheduler, id); break;
    case SCHEDULE_OP_RESUME: err = claw_scheduler_resume(scheduler, id); break;
    case SCHEDULE_OP_TRIGGER: err = claw_scheduler_trigger_now(scheduler, id); break;
    default: err = ESP_ERR_INVALID_ARG; break;
    }
    claw_service_ref_release(ref);
    return err;
}

static esp_err_t read_schedule(httpd_req_t *req, claw_scheduler_item_t **out)
{
    *out = NULL;
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    char *body = NULL;
    esp_err_t err = item ? http_server_read_body(req, SCHEDULE_BODY_MAX_BYTES, &body) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = claw_scheduler_parse_item_json_string(body, item);
    }
    free(body);
    if (err != ESP_OK) {
        free(item);
        return err;
    }
    *out = item;
    return ESP_OK;
}

static esp_err_t schedules_get_handler(httpd_req_t *req)
{
    claw_service_ref_handle_t ref = http_server_runtime()->scheduler;
    claw_scheduler_handle_t scheduler = ref ? claw_service_ref_acquire(ref) : NULL;
    bool enabled = scheduler != NULL;
    char *items = NULL;
    esp_err_t err = enabled ? claw_scheduler_list_json(scheduler, &items) : ESP_OK;
    if (enabled) {
        claw_service_ref_release(ref);
    }
    if (err != ESP_OK) {
        return automation_error(req, err, "schedule_conflict");
    }

    struct timeval now = {0};
    gettimeofday(&now, NULL);
    int64_t now_ms = (int64_t)now.tv_sec * 1000 + now.tv_usec / 1000;
    char prefix[RESPONSE_PREFIX_LEN];
    snprintf(prefix, sizeof(prefix), "{\"enabled\":%s,\"now_ms\":\"%" PRId64 "\",\"items\":%s", enabled ? "true" : "false",
             now_ms, enabled ? "" : "[]");
    err = send_wrapped_json(req, prefix, items);
    free(items);
    return err;
}

static esp_err_t schedule_create_handler(httpd_req_t *req)
{
    claw_scheduler_item_t *item = NULL;
    esp_err_t err = read_schedule(req, &item);
    if (err == ESP_OK) {
        err = schedule_apply(SCHEDULE_OP_ADD, NULL, item);
    }
    free(item);
    if (err != ESP_OK) {
        return automation_error(req, err, "schedule_conflict");
    }
    httpd_resp_set_status(req, "201 Created");
    return send_ok(req);
}

// Splits "<SCHEDULES_URI>/<id>[/<action>]"; the decoded id is heap-owned by the caller.
static esp_err_t schedule_path(httpd_req_t *req, char **out_id, char *action, size_t action_size)
{
    const char *path = req->uri + strlen(SCHEDULES_URI "/");
    size_t length = strcspn(path, "/?");
    action[0] = '\0';
    if (!length) {
        return ESP_ERR_INVALID_ARG;
    }
    if (path[length] == '/') {
        const char *name = path + length + 1;
        size_t name_length = strcspn(name, "?");
        if (!name_length || name_length >= action_size) {
            return ESP_ERR_NOT_FOUND;
        }
        memcpy(action, name, name_length);
        action[name_length] = '\0';
    }
    char *id = strndup(path, length);
    if (!id) {
        return ESP_ERR_NO_MEM;
    }
    http_server_url_decode_inplace(id);
    if (!id[0] || strlen(id) >= CLAW_SCHEDULER_ID_LEN) {
        free(id);
        return ESP_ERR_INVALID_ARG;
    }
    *out_id = id;
    return ESP_OK;
}

static esp_err_t schedule_handler(httpd_req_t *req)
{
    char action[SCHEDULE_ACTION_LEN];
    char *id = NULL;
    claw_scheduler_item_t *item = NULL;
    schedule_op_t op = SCHEDULE_OP_REMOVE;
    esp_err_t err = schedule_path(req, &id, action, sizeof(action));
    if (err == ESP_OK && req->method == HTTP_POST) {
        err = ESP_ERR_NOT_FOUND;
        for (size_t i = 0; i < sizeof(s_schedule_actions) / sizeof(s_schedule_actions[0]); ++i) {
            if (!strcmp(action, s_schedule_actions[i].name)) {
                op = s_schedule_actions[i].op;
                err = ESP_OK;
                break;
            }
        }
    } else if (err == ESP_OK && action[0]) {
        err = ESP_ERR_NOT_FOUND;
    } else if (err == ESP_OK && req->method == HTTP_PUT) {
        op = SCHEDULE_OP_UPDATE;
        err = read_schedule(req, &item);
        if (err == ESP_OK && strcmp(item->id, id)) {
            err = ESP_ERR_INVALID_ARG;
        }
    }
    if (err == ESP_OK) {
        err = schedule_apply(op, id, item);
    }
    free(id);
    free(item);
    return err == ESP_OK ? send_ok(req) : automation_error(req, err, "schedule_conflict");
}
#endif

esp_err_t http_server_register_automation_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        {.uri = RULES_URI, .method = HTTP_GET, .handler = rules_get_handler},
        {.uri = RULES_URI, .method = HTTP_PUT, .handler = rules_put_handler},
#if CONFIG_APP_SCHEDULER
        {.uri = SCHEDULES_URI, .method = HTTP_GET, .handler = schedules_get_handler},
        {.uri = SCHEDULES_URI, .method = HTTP_POST, .handler = schedule_create_handler},
        {.uri = SCHEDULES_URI "/*", .method = HTTP_PUT, .handler = schedule_handler},
        {.uri = SCHEDULES_URI "/*", .method = HTTP_POST, .handler = schedule_handler},
        {.uri = SCHEDULES_URI "/*", .method = HTTP_DELETE, .handler = schedule_handler},
#endif
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = http_server_register_runtime_route(server, &routes[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
