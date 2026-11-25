/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Exercises real lifecycle/workers/protocol parsing and file streaming; no native success stubs.
#include "claw_im_tg.h"
#include "claw_paths.h"
#include "claw_json.h"
#include "claw_task.h"
#include "esp_http_client.h"
#include "cJSON.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static _Thread_local int allocation_budget = -1;
static _Thread_local bool allocation_failed;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
static bool fail_alloc(void)
{
    if (allocation_budget < 0) {
        return false;
    }
    if (allocation_budget--) {
        return false;
    }
    allocation_failed = true; return true;
}

void *__wrap_malloc(size_t size)
{
    return fail_alloc() ? NULL : __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size)
{
    return fail_alloc() ? NULL : __real_calloc(count, size);
}

void *__wrap_realloc(void *ptr, size_t size)
{
    return fail_alloc() ? NULL : __real_realloc(ptr, size);
}

static const char *root_dir;
static const char *expected_message;
static size_t expected_offset;
const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? root_dir : NULL;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

static atomic_llong time_shift;
int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 + atomic_load(&time_shift);
}

uint32_t esp_random(void)
{
    static atomic_uint n = 1;
    return atomic_fetch_add(&n, 1);
}

static pthread_t workers[128];
static unsigned worker_count;
static atomic_int task_attempts, fail_task;
typedef struct {
    TaskFunction_t fn;
    void *arg;
} worker_t;
static void *work(void *ptr)
{
    worker_t worker = *(worker_t *)ptr;
    free(ptr);
    worker.fn(worker.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    assert(config->stack_size >= 6144 && !out);
    if (atomic_fetch_add(&task_attempts, 1) + 1 == atomic_load(&fail_task)) {
        return 0;
    }
    worker_t *worker = malloc(sizeof(*worker)); assert(worker); *worker = (worker_t) {
        fn, arg
    };
    assert(worker_count < 128 && !pthread_create(&workers[worker_count++], NULL, work, worker)); return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    pthread_exit(NULL);
}

static void join_workers(void)
{
    for (unsigned i = 0; i < worker_count; ++i) {
        assert(!pthread_join(workers[i], NULL));
    } worker_count = 0;
}

enum { GOOD, BAD_OK, BAD_JSON, OVER_BODY, OVER_HEADER, INCOMPLETE, NUL_BODY, BAD_UTF8, CANCEL,
       DEADLINE, SELF_STOP, SPLIT_FAIL, BLOCK_SEND, BAD_STATUS, DEEP
     };
static atomic_int mode, calls, active, media_calls, closed_calls, polls, sent_chars;
static atomic_bool cancel_flag, block_poll, poll_entered, send_entered, release_send, feed, fail_ingress;
static atomic_int ingress_calls, attachments, get_files;
static claw_im_tg_handle_t callback_owner;
static char saved_path[256];
static bool cancel(void *ctx)
{
    (void)ctx;
    return atomic_load(&cancel_flag);
}

struct host_http_t {
    esp_http_client_config_t config;
    const char *post;
    bool closed, complete, upload;
    int declared, written, scenario;
    const char *answer;
    size_t answer_offset;
    char *upload_bytes;
};
static bool polling(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/getUpdates") != NULL;
}

static bool file_info(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/getFile") != NULL;
}

static bool download(esp_http_client_handle_t c)
{
    return strstr(c->config.url, "/file/bot") != NULL;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect && config->crt_bundle_attach && config->timeout_ms > 0 && config->timeout_ms <= 2000);
    esp_http_client_handle_t c = __real_calloc(1, sizeof(*c)); assert(c); c->config = *config;
    c->scenario = polling(c) || file_info(c) || download(c) ? GOOD : atomic_load(&mode);
    atomic_fetch_add(&active, 1); return c;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    assert(c);
    free(c->upload_bytes);
    free(c);
    atomic_fetch_sub(&active, 1);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    if (c->closed) {
        return ESP_OK;
    }
    esp_http_client_event_t event = {.client = c, .user_data = c->config.user_data, .event_id = HTTP_EVENT_DISCONNECTED};
    assert(c->config.event_handler(&event) == ESP_OK); c->closed = true; atomic_fetch_add(&closed_calls, 1); return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    (void)c;
    assert(!strcmp(key, "Content-Type") && value[0]);
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *body, int size)
{
    assert((size_t)size == strlen(body));
    c->post = body;
    return ESP_OK;
}

static void emit(esp_http_client_handle_t c, const char *data, size_t size)
{
    esp_http_client_event_t e = {.client = c, .user_data = c->config.user_data, .event_id = HTTP_EVENT_ON_DATA,
                                 .data = (void *)data, .data_len = (int)size
                                };
    (void)c->config.event_handler(&e); // The real SDK parser ignores the returned error.
}

static void header(esp_http_client_handle_t c)
{
    char *large = NULL;
    if (c->scenario == OVER_HEADER) {
        large = malloc(9001);
        assert(large);
        memset(large, 'h', 9000);
        large[9000] = 0;
    }
    esp_http_client_event_t e = {.client = c, .user_data = c->config.user_data, .event_id = HTTP_EVENT_ON_HEADER,
                                 .header_key = "Content-Type", .header_value = large ? large : "application/json"
                                };
    (void)c->config.event_handler(&e); free(large);
    if (c->scenario == OVER_HEADER) {
        assert(c->closed);
    }
}

static const char *reply(int scenario)
{
    if (scenario == BAD_OK) {
        return "{\"ok\":false,\"description\":\"nope\"}";
    }
    if (scenario == BAD_JSON) {
        return "{\"ok\":true,\"result\":{}}trailing";
    }
    if (scenario == BAD_UTF8) {
        return "{\"ok\":true,\"result\":\"\xc0\xaf\"}";
    }
    if (scenario == DEEP) {
        return "{\"ok\":true,\"result\":[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]}";
    }
    return "{\"ok\":true,\"result\":{\"message_id\":1}}";
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    const char *body;
    if (polling(c)) {
        atomic_fetch_add(&polls, 1); atomic_store(&poll_entered, true);
        while (atomic_load(&block_poll)) {
            usleep(1000);
        }
        usleep(10000);
        cJSON *request = cJSON_Parse(c->post); assert(request);
        cJSON *offset = cJSON_GetObjectItem(request, "offset"); double n = offset ? offset->valuedouble : 0;
        body = atomic_load(&feed) && n <= 12 ?
               "{\"ok\":true,\"result\":[{\"update_id\":10,\"message\":{\"chat\":{\"id\":1.25},\"message_id\":1,\"text\":\"bad\"}},"
               "{\"update_id\":11,\"message\":{\"chat\":{\"id\":-9007199254740991},\"message_id\":9007199254740990,\"text\":\"hello\"}},"
               "{\"update_id\":12,\"message\":{\"chat\":{\"id\":1},\"message_id\":2,\"photo\":[{\"file_id\":\"image-id\"}]}}]}" :
               "{\"ok\":true,\"result\":[]}";
        cJSON_Delete(request);
    } else if (file_info(c)) {
        atomic_fetch_add(&get_files, 1);
        body = "{\"ok\":true,\"result\":{\"file_path\":\"photos/file_1.jpg\"}}";
    } else if (download(c)) {
        body = "image-bytes";
    } else {
        int call = atomic_fetch_add(&calls, 1) + 1;
        int budget = allocation_budget; allocation_budget = -1;
        cJSON *request = claw_json_parse_bounded(c->post, strlen(c->post), 65536); assert(request);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(request, "text")); assert(text);
        if (expected_message) {
            assert(!memcmp(text, expected_message + expected_offset, strlen(text)));
            expected_offset += strlen(text);
        }
        atomic_fetch_add(&sent_chars, strlen(text)); cJSON_Delete(request); allocation_budget = budget;
        if (c->scenario == SELF_STOP) {
            assert(claw_im_tg_stop(callback_owner, 10) == ESP_ERR_INVALID_STATE);
        }
        if (c->scenario == BLOCK_SEND) {
            atomic_store(&send_entered, true); while (!atomic_load(&release_send)) {
                usleep(1000);
            }
        }
        body = reply(c->scenario == SPLIT_FAIL && call == 2 ? BAD_OK : c->scenario);
    }
    header(c);
    if (c->closed) {
        return ESP_OK;
    }
    if (c->scenario == OVER_BODY) {
        char *chunk = malloc(4096); assert(chunk); memset(chunk, 'x', 4096);
        for (int i = 0; i < 40 && !c->closed; ++i) {
            emit(c, chunk, 4096);
        }
        free(chunk); assert(c->closed); return ESP_OK;
    }
    if (c->scenario == NUL_BODY) {
        emit(c, "bad\0json", 8);
        assert(c->closed);
        return ESP_OK;
    }
    if (c->scenario == CANCEL || c->scenario == DEADLINE) {
        emit(c, body, 1);
        if (c->scenario == CANCEL) {
            atomic_store(&cancel_flag, true);
        } else {
            atomic_store(&time_shift, INT64_C(31000000));
        }
        emit(c, body + 1, strlen(body) - 1); assert(c->closed); return ESP_OK;
    }
    emit(c, body, strlen(body));
    c->complete = c->scenario != INCOMPLETE;
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->scenario == BAD_STATUS ? 500 : 200;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    return c->complete;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int length)
{
    c->upload = true; c->declared = length; c->upload_bytes = calloc(1, length + 1); assert(c->upload_bytes);
    atomic_fetch_add(&media_calls, 1); return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int length)
{
    assert(c->upload && !c->closed); int n = length > 137 ? 137 : length;
    assert(c->written + n <= c->declared); memcpy(c->upload_bytes + c->written, data, n); c->written += n;
    if (c->scenario == CANCEL) {
        atomic_store(&cancel_flag, true);
    }
    return n;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    assert(c->written == c->declared && strstr(c->upload_bytes, "filename=\"upload.txt\""));
    assert(strstr(c->upload_bytes, "file-content") && strstr(c->upload_bytes, "caption"));
    c->answer = reply(c->scenario); header(c); emit(c, c->answer, 4); c->answer_offset = 4; return strlen(c->answer);
}

int esp_http_client_read(esp_http_client_handle_t c, char *data, int length)
{
    assert(c->answer && !c->closed);
    int n = strlen(c->answer) - c->answer_offset; if (n > length) {
        n = length;
    }
    memcpy(data, c->answer + c->answer_offset, n); emit(c, data, n); c->answer_offset += n;
    c->complete = c->answer_offset == strlen(c->answer) && c->scenario != INCOMPLETE;
    return n;
}

static esp_err_t ingress(const claw_im_gateway_inbound_event_t *event, void *ctx)
{
    (void)ctx; assert(!strcmp(event->channel, "telegram"));
    if (!strcmp(event->event_type, "message")) {
        assert(!strcmp(event->chat_id, "-9007199254740991") && !strcmp(event->message_id, "9007199254740990"));
        assert(!strcmp(event->text, "hello")); atomic_fetch_add(&ingress_calls, 1);
        if (atomic_exchange(&fail_ingress, false)) {
            return ESP_ERR_TIMEOUT;
        }
        assert(claw_im_tg_stop(callback_owner, 10) == ESP_ERR_INVALID_STATE);
    } else {
        cJSON *payload = cJSON_Parse(event->payload_json); assert(payload);
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "saved_path")); assert(path);
        strcpy(saved_path, path); FILE *f = fopen(path, "rb"); assert(f); char bytes[32];
        assert(fread(bytes, 1, sizeof(bytes), f) == 11 && !memcmp(bytes, "image-bytes", 11)); fclose(f);
        cJSON_Delete(payload); atomic_fetch_add(&attachments, 1);
    }
    return ESP_OK;
}

static void wait_true(atomic_bool *flag)
{
    for (int i = 0; i < 3000 && !atomic_load(flag); ++i) {
        usleep(1000);
    } assert(atomic_load(flag));
}

static void reset(int value)
{
    atomic_store(&mode, value);
    atomic_store(&calls, 0);
    atomic_store(&sent_chars, 0);
    atomic_store(&cancel_flag, false);
    atomic_store(&time_shift, 0);
}

static void *send_thread(void *arg)
{
    claw_im_gateway_handle_t g = arg;
    assert(claw_im_gateway_send_message(g, &(claw_im_gateway_message_t) {
        .channel = "telegram", .chat_id = "1", .message = "hold"
    }) == CLAW_IM_ERR_CANCELLED);
    return NULL;
}

int main(int argc, char **argv)
{
    assert(argc == 2); root_dir = argv[1];
    claw_im_gateway_config_t gateway_config = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    gateway_config.inbound_handler = ingress;
    claw_im_gateway_handle_t g; assert(claw_im_gateway_create(&gateway_config, &g) == ESP_OK);
    claw_im_tg_config_t config = {.gateway = g, .bot_token = "123:token", .storage_root_dir = root_dir, .enable_inbound_attachments = true, .max_inbound_file_bytes = 2 * 1024 * 1024};
    claw_im_tg_handle_t h, duplicate = NULL; assert(claw_im_tg_create(&config, &h) == ESP_OK); callback_owner = h;
    assert(claw_im_tg_create(&config, &duplicate) == ESP_ERR_INVALID_STATE && !duplicate);
    assert(!claw_im_gateway_channel_is_available(g, "telegram"));
    assert(claw_im_tg_set_token(h, "bad/token") == ESP_ERR_INVALID_ARG);
    atomic_store(&fail_task, 2); assert(claw_im_tg_start(h) == ESP_ERR_NO_MEM);
    assert(claw_im_tg_delete(h) == ESP_ERR_INVALID_STATE); assert(claw_im_tg_stop(h, 1000) == ESP_OK); join_workers();
    atomic_store(&fail_task, 0); assert(claw_im_tg_start(h) == ESP_OK); wait_true(&poll_entered);
    assert(claw_im_tg_set_token(h, "new:token") == ESP_ERR_INVALID_STATE);
    assert(claw_im_gateway_channel_is_available(g, "telegram"));
    const claw_im_gateway_control_t control = {.stop_requested = cancel};
    claw_im_gateway_message_t message = {.channel = "telegram", .chat_id = "1", .message = "hello", .control = &control};
    const int failures[] = {BAD_OK, BAD_JSON, OVER_BODY, OVER_HEADER, INCOMPLETE, NUL_BODY, BAD_UTF8, BAD_STATUS, DEEP};
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        reset(failures[i]); assert(claw_im_gateway_send_message(g, &message) != ESP_OK && atomic_load(&calls) == 1);
    }
    reset(CANCEL); assert(claw_im_gateway_send_message(g, &message) == CLAW_IM_ERR_CANCELLED);
    reset(DEADLINE); assert(claw_im_gateway_send_message(g, &message) == ESP_ERR_TIMEOUT);
    reset(SELF_STOP); assert(claw_im_gateway_send_message(g, &message) == ESP_OK);
    char *text = malloc(40003); assert(text); memset(text, 'a', 40000); text[40000] = 0; message.message = text;
    reset(SPLIT_FAIL); assert(claw_im_gateway_send_message(g, &message) == ESP_ERR_INVALID_RESPONSE && atomic_load(&calls) == 2);
    reset(GOOD); assert(claw_im_gateway_send_message(g, &message) == ESP_OK && atomic_load(&sent_chars) == 40000);
    memset(text, 'a', 4094); memcpy(text + 4094, "中", 3); memset(text + 4097, 'b', 4096); text[8193] = 0;
    expected_message = text; expected_offset = 0;
    reset(GOOD); assert(claw_im_gateway_send_message(g, &message) == ESP_OK && expected_offset == 8193);
    expected_message = NULL; free(text); message.message = "hello";
    bool allocation_complete = false;
    for (int n = 0; n < 100; ++n) {
        reset(GOOD); allocation_budget = n; allocation_failed = false;
        esp_err_t err = claw_im_gateway_send_message(g, &message); allocation_budget = -1;
        assert(allocation_failed ? err != ESP_OK : err == ESP_OK);
        if (!allocation_failed) {
            allocation_complete = true;
            break;
        }
    }
    assert(allocation_complete);
    reset(GOOD); atomic_store(&cancel_flag, true); assert(claw_im_gateway_send_message(g, &message) == CLAW_IM_ERR_CANCELLED && !atomic_load(&calls));
    char path[256]; snprintf(path, sizeof(path), "%s/upload.txt", root_dir);
    FILE *file = fopen(path, "wb"); assert(file); fputs("file-content", file); fclose(file);
    const claw_im_gateway_media_t media = {.channel = "telegram", .chat_id = "1", .path = path, .caption = "caption", .control = &control};
    reset(BAD_OK); assert(claw_im_gateway_send_file(g, &media) == ESP_ERR_INVALID_RESPONSE);
    reset(GOOD); assert(claw_im_gateway_send_image(g, &media) == ESP_OK);
    reset(CANCEL); assert(claw_im_gateway_send_file(g, &media) == CLAW_IM_ERR_CANCELLED);
    reset(GOOD); atomic_store(&feed, true); atomic_store(&fail_ingress, true);
    for (int i = 0; i < 6000 && !atomic_load(&attachments); ++i) {
        usleep(1000);
    }
    assert(atomic_load(&ingress_calls) == 2 && atomic_load(&attachments) == 1 && atomic_load(&get_files) == 1);
    atomic_store(&feed, false);
    reset(BLOCK_SEND); pthread_t sender; assert(!pthread_create(&sender, NULL, send_thread, g)); wait_true(&send_entered);
    assert(claw_im_tg_stop(h, 0) == ESP_ERR_TIMEOUT);
    assert(claw_im_tg_delete(h) == ESP_ERR_INVALID_STATE && claw_im_tg_start(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&release_send, true); assert(!pthread_join(sender, NULL)); assert(claw_im_tg_stop(h, 1000) == ESP_OK); join_workers();
    atomic_store(&block_poll, true); atomic_store(&poll_entered, false); assert(claw_im_tg_start(h) == ESP_OK); wait_true(&poll_entered);
    assert(claw_im_tg_stop(h, 1) == ESP_ERR_TIMEOUT); assert(claw_im_tg_delete(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&block_poll, false); assert(claw_im_tg_stop(h, 1000) == ESP_OK); join_workers();
    assert(claw_im_tg_set_token(h, "") == ESP_OK && claw_im_tg_start(h) == ESP_ERR_INVALID_STATE);
    assert(claw_im_tg_delete(h) == ESP_OK); assert(!atomic_load(&active));
    assert(claw_im_gateway_stop(g, 1000) == ESP_OK && claw_im_gateway_delete(g) == ESP_OK);
    reset(GOOD);
    claw_im_gateway_handle_t other; claw_im_tg_handle_t two;
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &g) == ESP_OK);
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &other) == ESP_OK);
    config.gateway = g; config.enable_inbound_attachments = false;
    assert(claw_im_tg_create(&config, &h) == ESP_OK);
    config.gateway = other; config.bot_token = "456:other";
    assert(claw_im_tg_create(&config, &two) == ESP_OK);
    assert(claw_im_tg_start(h) == ESP_OK && claw_im_tg_start(two) == ESP_OK);
    assert(claw_im_tg_stop(h, 1000) == ESP_OK);
    assert(!claw_im_gateway_channel_is_available(g, "telegram") && claw_im_gateway_channel_is_available(other, "telegram"));
    assert(claw_im_gateway_send_message(other, &message) == ESP_OK);
    assert(claw_im_tg_stop(two, 1000) == ESP_OK); join_workers();
    assert(claw_im_tg_delete(h) == ESP_OK && claw_im_tg_delete(two) == ESP_OK);
    assert(claw_im_gateway_stop(g, 0) == ESP_OK && claw_im_gateway_delete(g) == ESP_OK);
    assert(claw_im_gateway_stop(other, 0) == ESP_OK && claw_im_gateway_delete(other) == ESP_OK);
    assert(atomic_load(&closed_calls) >= 5 && !atomic_load(&active));
    puts("PASS: Telegram lifecycle, real worker shutdown, bounded JSON, controls, complete multipart responses, chunks and ingress");
}
