/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// One connection worker owns the SDK client; its event thread owns bounded frame assembly.
#include "qq_internal.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/task.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define QQ_CONNECT_GRACE_MS 10000
#define QQ_HEARTBEAT_DEFAULT_MS 30000
#define QQ_HEARTBEAT_MIN_MS 1000
#define QQ_HEARTBEAT_MAX_MS 300000
#define QQ_WS_URL_BYTES 1024
#define QQ_INTENTS ((1U << 30) | (1U << 25))
static const char *TAG = "im_qq";
typedef struct {
    claw_im_qq_handle_t owner;
    esp_websocket_client_handle_t client;
    esp_websocket_client_config_t config;
    char *url, *assembly;
    size_t size, capacity, frame_size, frame_offset;
    bool assembling, frame_fin;
    unsigned frame_opcode;
    atomic_bool connected, identify, reconnect, awaiting_ack;
    atomic_int interval_ms, sequence;
} connection_t;
static bool integer(cJSON *value, int minimum, int maximum, int *out)
{
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || value->valuedouble < minimum ||
            value->valuedouble > maximum || floor(value->valuedouble) != value->valuedouble) {
        return false;
    }
    *out = (int)value->valuedouble;
    return true;
}

static void clear_assembly(connection_t *c)
{
    free(c->assembly);
    c->assembly = NULL;
    c->capacity = c->size = c->frame_size = c->frame_offset = 0;
    c->assembling = false;
}

static esp_err_t complete_frame(connection_t *c)
{
    cJSON *root = claw_json_parse_bounded(c->assembly, c->size, QQ_FRAME_BYTES);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    int op, sequence;
    esp_err_t err = ESP_OK;
    if (!integer(cJSON_GetObjectItemCaseSensitive(root, "op"), 0, INT_MAX, &op)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *seq = cJSON_GetObjectItemCaseSensitive(root, "s");
    if (seq && !cJSON_IsNull(seq)) {
        if (!integer(seq, 0, INT_MAX, &sequence)) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            atomic_store(&c->sequence, sequence);
        }
    }
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "d");
    if (err == ESP_OK) {
        if (op == 10) {
            int interval;
            if (!integer(cJSON_GetObjectItemCaseSensitive(data, "heartbeat_interval"), QQ_HEARTBEAT_MIN_MS,
                         QQ_HEARTBEAT_MAX_MS, &interval)) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else {
                atomic_store(&c->interval_ms, interval);
                atomic_store(&c->identify, true);
            }
        } else if (op == 7 || op == 9) {
            atomic_store(&c->reconnect, true);
        } else if (op == 11) {
            atomic_store(&c->awaiting_ack, false);
        } else if (op == 0) {
            const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "t"));
            if (!kind || !cJSON_IsObject(data)) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else if (!strcmp(kind, "C2C_MESSAGE_CREATE") || !strcmp(kind, "GROUP_AT_MESSAGE_CREATE")) {
                if (xQueueSend(c->owner->frames, &c->assembly, 0) == pdTRUE) {
                    c->assembly = NULL;
                    c->capacity = 0;
                } else {
                    err = ESP_ERR_NO_MEM;
                }
            }
        }
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t receive_frame(connection_t *c, const esp_websocket_event_data_t *e)
{
    if (e->op_code >= 8) {
        return ESP_OK;    // SDK handles interleaved WebSocket control frames.
    }
    if ((e->op_code != 0 && e->op_code != 1) || e->data_len < 0 || e->payload_len < 0 || e->payload_offset < 0 ||
            (e->data_len && !e->data_ptr) || e->payload_len > QQ_FRAME_BYTES || e->payload_offset > e->payload_len ||
            e->data_len > e->payload_len - e->payload_offset) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (e->payload_offset == 0) {
        if (c->frame_offset != c->frame_size || (e->op_code == 0 && !c->assembling) ||
                (e->op_code == 1 && c->assembling)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (e->op_code == 1) {
            c->size = 0;
            c->assembling = true;
        }
        c->frame_size = e->payload_len;
        c->frame_offset = 0;
        c->frame_fin = e->fin;
        c->frame_opcode = e->op_code;
    } else if (c->frame_size != (size_t)e->payload_len || c->frame_offset != (size_t)e->payload_offset ||
               c->frame_fin != e->fin || c->frame_opcode != e->op_code) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if ((size_t)e->data_len > QQ_FRAME_BYTES - c->size) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = c->size + e->data_len + 1;
    if (needed > c->capacity) {
        size_t capacity = c->capacity ? c->capacity * 2 : IM_HTTP_IO_BYTES;
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > QQ_FRAME_BYTES + 1) {
            capacity = QQ_FRAME_BYTES + 1;
        }
        char *buffer = realloc(c->assembly, capacity);
        if (!buffer) {
            return ESP_ERR_NO_MEM;
        }
        c->assembly = buffer;
        c->capacity = capacity;
    }
    if (e->data_len) {
        memcpy(c->assembly + c->size, e->data_ptr, e->data_len);
    }
    c->size += e->data_len;
    c->frame_offset += e->data_len;
    c->assembly[c->size] = 0;
    if (c->frame_offset == c->frame_size && c->frame_fin) {
        esp_err_t err = complete_frame(c);
        clear_assembly(c);
        return err;
    }
    return ESP_OK;
}

static void ws_event(void *ctx, esp_event_base_t base, int32_t event, void *data)
{
    (void)base;
    connection_t *c = ctx;
    if (atomic_load(&c->owner->stop)) {
        return;
    }
    if (event == WEBSOCKET_EVENT_CONNECTED) {
        atomic_store(&c->connected, true);
    } else if (event == WEBSOCKET_EVENT_DISCONNECTED || event == WEBSOCKET_EVENT_ERROR) {
        atomic_store(&c->connected, false);
        atomic_store(&c->reconnect, true);
    } else if (event == WEBSOCKET_EVENT_DATA && data && !atomic_load(&c->reconnect)) {
        esp_err_t err = receive_frame(c, data);
        if (err != ESP_OK) {
            clear_assembly(c);
            atomic_store(&c->reconnect, true);
            ESP_LOGW(TAG, "Rejected WebSocket frame: %s", esp_err_to_name(err));
        }
    }
}

static esp_err_t send_json(connection_t *c, cJSON *body)
{
    if (atomic_load(&c->owner->stop)) {
        return CLAW_IM_ERR_CANCELLED;
    }
    char *json = cJSON_PrintUnformatted(body);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    size_t size = strlen(json);
    int sent = esp_websocket_client_send_text(c->client, json, size, pdMS_TO_TICKS(1000));
    free(json);
    return sent == (int)size ? ESP_OK : ESP_FAIL;
}

static esp_err_t identify(connection_t *c)
{
    qq_control_t control;
    qq_control_init(&control, c->owner, NULL, IM_HTTP_REQUEST_MS);
    char *auth = NULL;
    esp_err_t err = qq_get_auth(c->owner, &control.control, &auth);
    cJSON *body = cJSON_CreateObject(), *data = body ? cJSON_AddObjectToObject(body, "d") : NULL;
    if (err == ESP_OK &&
            (!data || !cJSON_AddStringToObject(data, "token", auth) ||
             !cJSON_AddNumberToObject(data, "intents", QQ_INTENTS) || !cJSON_AddNumberToObject(body, "op", 2))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = send_json(c, body);
    }
    cJSON_Delete(body);
    free(auth);
    return err;
}

static esp_err_t heartbeat(connection_t *c)
{
    cJSON *body = cJSON_CreateObject();
    int seq = atomic_load(&c->sequence);
    esp_err_t err = ESP_OK;
    if (!body || !cJSON_AddNumberToObject(body, "op", 1) ||
            !(seq >= 0 ? cJSON_AddNumberToObject(body, "d", seq) : cJSON_AddNullToObject(body, "d"))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        atomic_store(&c->awaiting_ack, true);
        err = send_json(c, body);
    }
    cJSON_Delete(body);
    return err;
}

static esp_err_t discover(connection_t *c)
{
    cJSON *root = NULL;
    esp_err_t err = qq_request(c->owner, QQ_API_BASE "/gateway", NULL, NULL, &root);
    if (err == ESP_OK) {
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "url"));
        if (!url || strncmp(url, "wss://", 6) || strlen(url) >= QQ_WS_URL_BYTES) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            char *http_url = claw_utils_string_dup_printf("https://%s", url + 6);
            if (!http_url) {
                err = ESP_ERR_NO_MEM;
            } else if (!claw_http_url_allowed(http_url, "*")) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
            free(http_url);
            if (err == ESP_OK && !(c->url = strdup(url))) {
                err = ESP_ERR_NO_MEM;
            }
        }
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t run_connection(claw_im_qq_handle_t h)
{
    connection_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    c->owner = h;
    atomic_init(&c->connected, false);
    atomic_init(&c->identify, false);
    atomic_init(&c->reconnect, false);
    atomic_init(&c->awaiting_ack, false);
    atomic_init(&c->interval_ms, QQ_HEARTBEAT_DEFAULT_MS);
    atomic_init(&c->sequence, -1);
    esp_err_t err = discover(c);
    if (err == ESP_OK && atomic_load(&h->stop)) {
        err = CLAW_IM_ERR_CANCELLED;
    }
    if (err == ESP_OK) {
        c->config.uri = c->url;
        c->config.buffer_size = 1024;
        c->config.task_stack = 8192;
        c->config.task_prio = 5;
        c->config.network_timeout_ms = IM_HTTP_SOCKET_MS;
        c->config.disable_auto_reconnect = true;
        c->config.crt_bundle_attach = esp_crt_bundle_attach;
        c->config.user_context = c;
        c->client = esp_websocket_client_init(&c->config);
        if (!c->client) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = esp_websocket_register_events(c->client, WEBSOCKET_EVENT_ANY, ws_event, c);
    }
    if (err == ESP_OK) {
        err = esp_websocket_client_start(c->client);
    }
    int64_t began = esp_timer_get_time(), last = began;
    bool identified = false;
    while (err == ESP_OK && !atomic_load(&h->stop) && !atomic_load(&c->reconnect)) {
        if (atomic_exchange(&c->identify, false)) {
            err = identify(c);
            identified = err == ESP_OK;
            last = esp_timer_get_time();
        } else if (identified && atomic_load(&c->connected) &&
                   esp_timer_get_time() - last >= (int64_t)atomic_load(&c->interval_ms) * 1000) {
            if (atomic_load(&c->awaiting_ack)) {
                err = ESP_ERR_TIMEOUT;
            } else {
                err = heartbeat(c);
            }
            last = esp_timer_get_time();
        }
        if (!identified && esp_timer_get_time() - began >= (int64_t)QQ_CONNECT_GRACE_MS * 1000) {
            err = ESP_ERR_TIMEOUT;
        }
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    if (c->client) {
        // SDK destroy waits for its event task. Host stop can time out while this worker retains ownership.
        esp_err_t cleanup = esp_websocket_client_destroy(c->client);
        if (cleanup != ESP_OK) {
            err = cleanup;
        }
    }
    clear_assembly(c);
    free(c->url);
    free(c);
    return err;
}

void qq_connection_task(void *ctx)
{
    claw_im_qq_handle_t h = ctx;
    while (!atomic_load(&h->stop) && !atomic_load(&h->started)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (claw_im_gateway_wait_network(h->gateway, &h->stop)) {
        esp_err_t err = run_connection(h);
        if (err != ESP_OK && !atomic_load(&h->stop)) {
            ESP_LOGW(TAG, "Connection ended: %s", esp_err_to_name(err));
        }
        for (unsigned i = 0; i < QQ_RETRY_MS / 50 && !atomic_load(&h->stop); ++i) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    atomic_store(&h->connection_live, false);
    claw_task_delete(NULL);
}
