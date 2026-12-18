/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// The connection worker owns every SDK call. SDK callbacks only assemble and enqueue bounded frames.
#include "feishu_internal.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/task.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define FEISHU_CONNECT_MS 10000
#define FEISHU_PING_MS 120000
#define FEISHU_RETRY_MS 3000
#define FEISHU_PARTS 16
#define FEISHU_ASSEMBLIES 2
#define FEISHU_PART_TTL_US 5000000
#define FEISHU_WS_URL_BYTES 1024
#define IM_HTTP_IO_BYTES 2048
#define IM_HTTP_SOCKET_MS 2000
static const char *TAG = "im_feishu";
typedef struct {
    char id[CLAW_IM_FEISHU_HEADER_VALUE_BYTES], trace[CLAW_IM_FEISHU_HEADER_VALUE_BYTES];
    unsigned count, received;
    char *parts[FEISHU_PARTS];
    size_t lengths[FEISHU_PARTS], bytes;
    int64_t expires;
} multipart_t;
typedef struct {
    claw_im_feishu_handle_t owner;
    esp_websocket_client_handle_t client;
    esp_websocket_client_config_t config;
    QueueHandle_t frames;
    char *url, *assembly;
    size_t size, capacity, frame_size, frame_offset;
    bool assembling, frame_fin;
    unsigned frame_opcode;
    atomic_bool connected, reconnect;
    int service, interval_ms, retry_ms, nonce_ms;
    bool awaiting_pong;
    multipart_t messages[FEISHU_ASSEMBLIES]; // Worker-only; SDK callback only touches assembly and frames queue.
} connection_t;
static void clear_assembly(connection_t *c)
{
    free(c->assembly);
    c->assembly = NULL;
    c->capacity = c->size = c->frame_size = c->frame_offset = 0;
    c->assembling = false;
}

static esp_err_t complete_frame(connection_t *c)
{
    claw_im_feishu_frame_handle_t frame = NULL;
    esp_err_t err = claw_im_feishu_frame_create(
    &(claw_im_feishu_frame_config_t) {
        .data = (const uint8_t *)c->assembly, .length = c->size
    }, &frame);
    if (err == ESP_OK && xQueueSend(c->frames, &frame, 0) != pdTRUE) {
        err = ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        claw_im_feishu_frame_delete(frame);
    }
    return err;
}

static esp_err_t receive_frame(connection_t *c, const esp_websocket_event_data_t *e)
{
    if (e->op_code >= 8) {
        return ESP_OK;    // SDK handles interleaved WebSocket control frames.
    }
    if ((e->op_code != 0 && e->op_code != 2) || e->data_len < 0 || e->payload_len < 0 || e->payload_offset < 0 ||
            (e->data_len && !e->data_ptr) || e->payload_len > CLAW_IM_FEISHU_FRAME_BYTES ||
            e->payload_offset > e->payload_len || e->data_len > e->payload_len - e->payload_offset) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (e->payload_offset == 0) {
        if (c->frame_offset != c->frame_size || (e->op_code == 0 && !c->assembling) ||
                (e->op_code == 2 && c->assembling)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (e->op_code == 2) {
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
    if ((size_t)e->data_len > CLAW_IM_FEISHU_FRAME_BYTES - c->size) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = c->size + e->data_len + 1;
    if (needed > c->capacity) {
        size_t capacity = c->capacity ? c->capacity * 2 : IM_HTTP_IO_BYTES;
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > CLAW_IM_FEISHU_FRAME_BYTES + 1) {
            capacity = CLAW_IM_FEISHU_FRAME_BYTES + 1;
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

static void clear_message(multipart_t *m)
{
    for (size_t i = 0; i < FEISHU_PARTS; i++) {
        free(m->parts[i]);
    }
    memset(m, 0, sizeof(*m));
}

static void expire_messages(connection_t *c)
{
    for (size_t i = 0; i < FEISHU_ASSEMBLIES; i++) {
        if (c->messages[i].count && esp_timer_get_time() >= c->messages[i].expires) {
            clear_message(&c->messages[i]);
        }
    }
}

static bool decimal(const char *s, unsigned maximum, unsigned *out)
{
    if (!s || !*s) {
        return false;
    }
    unsigned value = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || value > maximum / 10) {
            return false;
        }
        value = value * 10 + (unsigned)(*s - '0');
        if (value > maximum) {
            return false;
        }
    }
    *out = value;
    return true;
}

static esp_err_t combine(connection_t *c, claw_im_feishu_frame_handle_t frame, const claw_im_feishu_frame_info_t *info,
                         char **out)
{
    *out = NULL;
    char total_text[16], sequence_text[16];
    esp_err_t sum_err = claw_im_feishu_frame_get_header(frame, "sum", total_text, sizeof(total_text));
    esp_err_t seq_err = claw_im_feishu_frame_get_header(frame, "seq", sequence_text, sizeof(sequence_text));
    unsigned total = 1, sequence = 0;
    if (sum_err != ESP_ERR_NOT_FOUND || seq_err != ESP_ERR_NOT_FOUND) {
        if (sum_err != ESP_OK || seq_err != ESP_OK || !decimal(total_text, FEISHU_PARTS, &total) ||
                !decimal(sequence_text, FEISHU_PARTS - 1, &sequence) || !total || sequence >= total) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (!info->payload_length || memchr(info->payload, 0, info->payload_length)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (total == 1) {
        *out = strndup((const char *)info->payload, info->payload_length);
        return *out ? ESP_OK : ESP_ERR_NO_MEM;
    }
    // Header strings live in a temporary heap object, not on the task stack.
    multipart_t *key = calloc(1, sizeof(*key));
    if (!key) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_im_feishu_frame_get_header(frame, "message_id", key->id, sizeof(key->id));
    esp_err_t trace_err = claw_im_feishu_frame_get_header(frame, "trace_id", key->trace, sizeof(key->trace));
    if (err != ESP_OK || !key->id[0] || (trace_err != ESP_OK && trace_err != ESP_ERR_NOT_FOUND)) {
        free(key);
        return ESP_ERR_INVALID_RESPONSE;
    }
    multipart_t *m = NULL, *empty = NULL;
    for (size_t i = 0; i < FEISHU_ASSEMBLIES; i++) {
        if (!c->messages[i].count) {
            empty = &c->messages[i];
        } else if (!strcmp(c->messages[i].id, key->id)) {
            m = &c->messages[i];
        }
    }
    if (!m) {
        m = empty;
        if (!m) {
            free(key);
            return ESP_ERR_NO_MEM;
        }
        strcpy(m->id, key->id);
        strcpy(m->trace, key->trace);
        m->count = total;
    }
    if (m->count != total || strcmp(m->trace, key->trace)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    free(key);
    if (err != ESP_OK) {
        return err;
    }
    if (m->parts[sequence]) {
        if (m->lengths[sequence] != info->payload_length ||
                memcmp(m->parts[sequence], info->payload, info->payload_length)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        return ESP_OK;
    }
    if (info->payload_length > CLAW_IM_FEISHU_FRAME_BYTES - m->bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    m->parts[sequence] = malloc(info->payload_length);
    if (!m->parts[sequence]) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(m->parts[sequence], info->payload, info->payload_length);
    m->lengths[sequence] = info->payload_length;
    m->bytes += info->payload_length;
    m->received++;
    m->expires = esp_timer_get_time() + FEISHU_PART_TTL_US;
    if (m->received < m->count) {
        return ESP_OK;
    }
    char *payload = malloc(m->bytes + 1);
    if (!payload) {
        return ESP_ERR_NO_MEM;
    }
    size_t length = 0;
    for (size_t i = 0; i < m->count; i++) {
        memcpy(payload + length, m->parts[i], m->lengths[i]);
        length += m->lengths[i];
    }
    payload[length] = 0;
    clear_message(m);
    *out = payload;
    return ESP_OK;
}

static esp_err_t send_bytes(connection_t *c, const uint8_t *bytes, size_t length)
{
    if (atomic_load(&c->owner->stop)) {
        return CLAW_IM_ERR_CANCELLED;
    }
    int sent = esp_websocket_client_send_bin(c->client, (const char *)bytes, length, pdMS_TO_TICKS(1000));
    return sent == (int)length ? ESP_OK : ESP_FAIL;
}

static esp_err_t update_number(cJSON *config, const char *key, int minimum, int maximum, int *milliseconds)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(config, key);
    if (!value) {
        return ESP_OK;
    }
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || value->valuedouble < minimum ||
            value->valuedouble > maximum || floor(value->valuedouble) != value->valuedouble) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *milliseconds = (int)value->valuedouble * 1000;
    return ESP_OK;
}

static esp_err_t configure(connection_t *c, cJSON *config)
{
    if (!cJSON_IsObject(config)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    esp_err_t err = update_number(config, "PingInterval", 1, 300, &c->interval_ms);
    if (err == ESP_OK) {
        err = update_number(config, "ReconnectInterval", 1, 300, &c->retry_ms);
    }
    if (err == ESP_OK) {
        err = update_number(config, "ReconnectNonce", 0, 60, &c->nonce_ms);
    }
    return err;
}

static esp_err_t process_frame(connection_t *c, claw_im_feishu_frame_handle_t frame)
{
    claw_im_feishu_frame_info_t info;
    char type[32];
    if (claw_im_feishu_frame_get_info(frame, &info) != ESP_OK || info.service != c->service ||
            claw_im_feishu_frame_get_header(frame, "type", type, sizeof(type)) != ESP_OK) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (info.method == 0) {
        if (strcmp(type, "pong")) {
            return ESP_OK;
        }
        c->awaiting_pong = false;
        if (!info.payload_length) {
            return ESP_OK;
        }
        cJSON *config =
            claw_json_parse_bounded((const char *)info.payload, info.payload_length, CLAW_IM_FEISHU_FRAME_BYTES);
        esp_err_t err = configure(c, config);
        cJSON_Delete(config);
        return err;
    }
    if (info.method != 1) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (strcmp(type, "event")) {
        return ESP_OK;
    }
    char *payload = NULL;
    esp_err_t err = combine(c, frame, &info, &payload);
    if (err != ESP_OK || !payload) {
        return err;
    }
    cJSON *root = claw_json_parse_bounded(payload, strlen(payload), CLAW_IM_FEISHU_FRAME_BYTES);
    if (!cJSON_IsObject(root)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON_Delete(root);
    if (err == ESP_OK && xQueueSend(c->owner->frames, &payload, 0) == pdTRUE) {
        payload = NULL;
    } else if (err == ESP_OK) {
        err = ESP_ERR_NO_MEM;
    }
    free(payload);
    // Acknowledges local volatile admission. Shutdown does not persist or replay accepted effects.
    const char *answer = err == ESP_OK ? "{\"code\":200}" : "{\"code\":500}";
    uint8_t *wire = NULL;
    size_t length = 0;
    esp_err_t encoded =
        claw_im_feishu_frame_encode_response(frame, (const uint8_t *)answer, strlen(answer), &wire, &length);
    if (encoded == ESP_OK) {
        encoded = send_bytes(c, wire, length);
    }
    free(wire);
    return encoded;
}

static bool service_id(const char *url, int *out)
{
    const char *query = strchr(url, '?');
    if (!query) {
        return false;
    }
    bool found = false;
    for (const char *p = query + 1; *p;) {
        const char *end = strchr(p, '&');
        if (!end) {
            end = p + strlen(p);
        }
        const char *eq = memchr(p, '=', end - p);
        if (eq && eq - p == 10 && !memcmp(p, "service_id", 10)) {
            if (found || end - eq <= 1 || end - eq > 11) {
                return false;
            }
            char value[12];
            memcpy(value, eq + 1, end - eq - 1);
            value[end - eq - 1] = 0;
            unsigned n;
            if (!decimal(value, INT_MAX, &n)) {
                return false;
            }
            *out = (int)n;
            found = true;
        }
        p = *end ? end + 1 : end;
    }
    return found;
}

static esp_err_t discover(connection_t *c)
{
    cJSON *root = NULL;
    esp_err_t err = claw_im_feishu_api_get_endpoint(c->owner->api, NULL, &root);
    if (err == ESP_OK) {
        cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "URL"));
        if (!url || strncmp(url, "wss://", 6) || strlen(url) >= FEISHU_WS_URL_BYTES || !service_id(url, &c->service)) {
            err = ESP_ERR_INVALID_RESPONSE;
        } else {
            char *http = claw_utils_string_dup_printf("https://%s", url + 6);
            if (!http) {
                err = ESP_ERR_NO_MEM;
            } else if (!claw_http_url_allowed(http, "*")) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
            free(http);
            if (err == ESP_OK && !(c->url = strdup(url))) {
                err = ESP_ERR_NO_MEM;
            }
        }
        cJSON *config = cJSON_GetObjectItemCaseSensitive(data, "ClientConfig");
        if (err == ESP_OK && config) {
            err = configure(c, config);
        }
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t run_connection(claw_im_feishu_handle_t h, uint32_t *retry_ms)
{
    connection_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    c->owner = h;
    c->interval_ms = FEISHU_PING_MS;
    c->retry_ms = FEISHU_RETRY_MS;
    atomic_init(&c->connected, false);
    atomic_init(&c->reconnect, false);
    c->frames = xQueueCreate(FEISHU_QUEUE_SIZE, sizeof(claw_im_feishu_frame_handle_t));
    esp_err_t err = c->frames ? discover(c) : ESP_ERR_NO_MEM;
    if (err == ESP_OK && atomic_load(&h->stop)) {
        err = CLAW_IM_ERR_CANCELLED;
    }
    if (err == ESP_OK) {
        c->config.uri = c->url;
        c->config.buffer_size = 2048;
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
    bool pinged = false;
    while (err == ESP_OK && !atomic_load(&h->stop) && !atomic_load(&c->reconnect)) {
        expire_messages(c);
        claw_im_feishu_frame_handle_t frame = NULL;
        if (xQueueReceive(c->frames, &frame, pdMS_TO_TICKS(20)) == pdTRUE) {
            err = process_frame(c, frame);
            claw_im_feishu_frame_delete(frame);
        }
        if (err == ESP_OK && atomic_load(&c->connected) &&
                (!pinged || esp_timer_get_time() - last >= (int64_t)c->interval_ms * 1000)) {
            if (c->awaiting_pong) {
                err = ESP_ERR_TIMEOUT;
            } else {
                uint8_t *wire = NULL;
                size_t length = 0;
                err = claw_im_feishu_frame_encode_ping(c->service, &wire, &length);
                if (err == ESP_OK) {
                    c->awaiting_pong = true;
                    err = send_bytes(c, wire, length);
                }
                free(wire);
                last = esp_timer_get_time();
                pinged = true;
            }
        }
        if (!atomic_load(&c->connected) && esp_timer_get_time() - began >= (int64_t)FEISHU_CONNECT_MS * 1000) {
            err = ESP_ERR_TIMEOUT;
        }
    }
    if (c->client) {
        // Destroy waits for the SDK event task. Keep h->connection_live true until it completes.
        esp_err_t cleanup = esp_websocket_client_destroy(c->client);
        if (cleanup != ESP_OK) {
            err = cleanup;
        }
    }
    *retry_ms = c->retry_ms + (c->nonce_ms ? esp_random() % (unsigned)c->nonce_ms : 0);
    if (c->frames) {
        claw_im_feishu_frame_handle_t frame;
        while (xQueueReceive(c->frames, &frame, 0) == pdTRUE) {
            claw_im_feishu_frame_delete(frame);
        }
        vQueueDelete(c->frames);
    }
    for (size_t i = 0; i < FEISHU_ASSEMBLIES; i++) {
        clear_message(&c->messages[i]);
    }
    clear_assembly(c);
    free(c->url);
    free(c);
    return err;
}

void feishu_connection_task(void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    while (!atomic_load(&h->stop) && !atomic_load(&h->started)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (claw_im_gateway_wait_network(h->gateway, &h->stop)) {
        uint32_t retry = FEISHU_RETRY_MS;
        esp_err_t err = run_connection(h, &retry);
        if (err != ESP_OK && !atomic_load(&h->stop)) {
            ESP_LOGW(TAG, "Connection ended: %s", esp_err_to_name(err));
        }
        for (uint32_t waited = 0; waited < retry && !atomic_load(&h->stop); waited += 50) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    atomic_store(&h->connection_live, false);
    claw_task_delete(NULL);
}
