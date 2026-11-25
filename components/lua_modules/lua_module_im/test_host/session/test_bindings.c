/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real IM object/command code with durable NVS and synchronous Agent callback doubles.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_im_session_command.h"
#include "nvs.h"

typedef struct {
    char name[16];
    void *durable, *staged;
    size_t size, staged_size;
} store_t;
static store_t stores[8];
static pthread_mutex_t store_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool fail_commit, fail_open, long_list;
static atomic_uint created, opened, deleted;
static pthread_mutex_t agent_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool live;
    unsigned owner;
} live[128];
static unsigned next_id;
static claw_im_session_handle_t owners[3];
const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "mock failure";
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    pthread_mutex_lock(&store_lock);
    for (unsigned i = 0; i < 8; ++i) {
        if (!strcmp(stores[i].name, name)) {
            *out = i + 1;
            pthread_mutex_unlock(&store_lock);
            return ESP_OK;
        }
    }
    if (mode == NVS_READWRITE) {
        for (unsigned i = 0; i < 8; ++i) {
            if (!stores[i].name[0]) {
                strcpy(stores[i].name, name);
                *out = i + 1;
                pthread_mutex_unlock(&store_lock);
                return ESP_OK;
            }
        }
    }
    pthread_mutex_unlock(&store_lock);
    return ESP_ERR_NVS_NOT_FOUND;
}

void nvs_close(nvs_handle_t h)
{
    pthread_mutex_lock(&store_lock);
    free(stores[h - 1].staged);
    stores[h - 1].staged = NULL;
    pthread_mutex_unlock(&store_lock);
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *size)
{
    assert(!strcmp(key, "bindings"));
    pthread_mutex_lock(&store_lock);
    store_t *s = &stores[h - 1];
    esp_err_t err = !s->durable ? ESP_ERR_NVS_NOT_FOUND : out && *size < s->size ? ESP_ERR_INVALID_SIZE : ESP_OK;
    if (err == ESP_OK) {
        if (out) {
            memcpy(out, s->durable, s->size);
        }
        *size = s->size;
    }
    pthread_mutex_unlock(&store_lock);
    return err;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t size)
{
    assert(!strcmp(key, "bindings"));
    pthread_mutex_lock(&store_lock);
    store_t *s = &stores[h - 1];
    free(s->staged);
    s->staged = malloc(size);
    assert(s->staged);
    memcpy(s->staged, data, size);
    s->staged_size = size;
    pthread_mutex_unlock(&store_lock);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    if (atomic_load(&fail_commit)) {
        return ESP_FAIL;
    }
    pthread_mutex_lock(&store_lock);
    store_t *s = &stores[h - 1];
    free(s->durable);
    s->durable = s->staged;
    s->size = s->staged_size;
    s->staged = NULL;
    pthread_mutex_unlock(&store_lock);
    return ESP_OK;
}

esp_err_t agent_host_session_create(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                    claw_agent_session_persistence_t persistence, uint32_t *out)
{
    (void)persistence;
    assert(ctx && h);
    pthread_mutex_lock(&agent_lock);
    unsigned id = ++next_id;
    assert(id < 128);
    live[id].live = true;
    live[id].owner = (unsigned)(uintptr_t)h;
    *out = id;
    atomic_fetch_add(&created, 1);
    pthread_mutex_unlock(&agent_lock);
    return ESP_OK;
}

esp_err_t agent_host_session_open(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                  uint32_t id)
{
    assert(ctx && h);
    atomic_fetch_add(&opened, 1);
    if (atomic_load(&fail_open)) {
        return ESP_FAIL;
    }
    pthread_mutex_lock(&agent_lock);
    bool valid = id < 128 && live[id].live && live[id].owner == (uintptr_t)h;
    pthread_mutex_unlock(&agent_lock);
    return valid ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t agent_host_session_delete(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                    uint32_t id)
{
    assert(h && ctx);
    pthread_mutex_lock(&agent_lock);
    assert(id < 128 && live[id].live);
    live[id].live = false;
    atomic_fetch_add(&deleted, 1);
    pthread_mutex_unlock(&agent_lock);
    // Mirrors the application bridge; catches IM cleanup performed under its own mutex.
    return claw_im_session_forget(owners[(uintptr_t)h], id);
}

esp_err_t agent_host_session_list(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                  uint32_t *ids, size_t capacity, size_t *count)
{
    assert(h && ctx);
    *count = 0;
    if (atomic_load(&long_list)) {
        *count = 512;
        if (capacity < 512) {
            return ESP_ERR_INVALID_SIZE;
        }
        for (unsigned i = 0; i < 512; ++i) {
            ids[i] = UINT32_C(3000000000) + i;
        }
        return ESP_OK;
    }
    pthread_mutex_lock(&agent_lock);
    for (unsigned i = 1; i <= next_id; ++i) {
        if (live[i].live && live[i].owner == (uintptr_t)h) {
            if (*count < capacity) {
                ids[*count] = i;
            }
            ++*count;
        }
    }
    pthread_mutex_unlock(&agent_lock);
    return *count > capacity ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

esp_err_t claw_im_catalog_note(claw_im_catalog_handle_t h, uint32_t id, const char *channel, const char *chat,
                               const char *text)
{
    (void)h;
    (void)id;
    (void)channel;
    (void)chat;
    (void)text;
    return ESP_OK;
}

typedef struct {
    claw_im_session_handle_t h;
    unsigned count;
    char *text;
    uint32_t session, request;
    bool fail;
} capture_t;
static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    capture_t *capture = ctx;
    uint32_t selected;
    esp_err_t err = claw_im_session_get_selected(capture->h, event->source_channel, event->chat_id, &selected);
    assert(err == ESP_OK || err == ESP_ERR_NOT_FOUND); // No callback under the IM mutex.
    free(capture->text);
    capture->text = strdup(event->text);
    assert(capture->text);
    capture->session = event->session_id;
    capture->request = event->request_id;
    capture->count++;
    assert(event->event_id[0] && !strcmp(event->correlation_id, "message-id"));
    return capture->fail ? ESP_FAIL : ESP_OK;
}

static claw_im_session_handle_t make(const char *name, unsigned agent, capture_t *capture)
{
    claw_im_session_config_t config = {
        .agent = (void *)(uintptr_t)agent, .bindings_namespace = name, .publish = publish, .publish_ctx = capture
    };
    claw_im_session_handle_t h = NULL;
    assert(claw_im_session_create(&config, &h) == ESP_OK);
    capture->h = h;
    owners[agent] = h;
    return h;
}

static void *prepare(void *param)
{
    claw_im_session_input_t input;
    assert(claw_im_session_prepare_input(param, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_OK);
    assert(input.session_id && !input.request_id);
    return NULL;
}

int main(void)
{
    capture_t a = {0}, b = {0};
    claw_im_session_handle_t first = make("binding_a", 1, &a), second = make("binding_b", 2, &b);
    pthread_t threads[8];
    for (unsigned i = 0; i < 8; ++i) {
        assert(!pthread_create(&threads[i], NULL, prepare, first));
    }
    for (unsigned i = 0; i < 8; ++i) {
        assert(!pthread_join(threads[i], NULL));
    }
    assert(atomic_load(&created) == 1);
    prepare(second);
    assert(atomic_load(&created) == 2);
    uint32_t first_id, second_id;
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_OK);
    assert(claw_im_session_get_selected(second, "web", "same-chat", &second_id) == ESP_OK && first_id != second_id);
    assert(claw_im_session_note_input_request(first, "web", "same-chat", first_id, 55) == ESP_OK);
    uint32_t request = 0;
    assert(claw_im_session_get_input_request(first, "web", "same-chat", first_id, &request) == ESP_OK && request == 55);
    assert(claw_im_session_get_input_request(first, "web", "same-chat", second_id, &request) == ESP_OK && !request);
    claw_im_session_input_t input;
    assert(claw_im_session_prepare_input(first, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_OK &&
           input.request_id == 55);
    assert(claw_im_session_prepare_input(second, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_OK &&
           !input.request_id);
    assert(claw_im_session_clear_input_request(first, first_id, 54) == ESP_OK);
    assert(claw_im_session_prepare_input(first, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_OK &&
           input.request_id == 55);
    assert(claw_im_session_delete(first) == ESP_OK);
    first = make("binding_a", 1, &a);
    assert(claw_im_session_prepare_input(first, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_OK);
    assert(input.session_id == first_id && !input.request_id && atomic_load(&created) == 2);
    assert(claw_im_session_publish_message(first, "web", "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                           "<&>", NULL, "message-id") == ESP_OK);
    assert(strstr(a.text, "&lt;&amp;&gt;") && a.session == first_id);
    unsigned before = atomic_load(&created);
    assert(claw_im_session_publish_message(first, "web", "web", "command-chat",
                                           CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, "/session list", NULL,
                                           "message-id") == ESP_OK &&
           a.session == 0 && !strcmp(a.text, "/session list"));
    assert(atomic_load(&created) == before);
    a.fail = true;
    assert(claw_im_session_publish_message(first, "web", "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                           "one delivery attempt", NULL, "message-id") == ESP_FAIL);
    a.fail = false;
    char *large = malloc(65537);
    assert(large);
    memset(large, '<', 65536);
    large[65536] = 0;
    assert(claw_im_session_publish_message(first, "web", "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                           large, NULL, "message-id") == ESP_ERR_INVALID_SIZE);
    free(large);
    assert(claw_im_session_publish_message(first, "web", "channel-name-that-is-too-long", "chat",
                                           CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, "bad route", NULL,
                                           "message-id") == ESP_ERR_INVALID_SIZE);
    assert(claw_im_session_select(first, "web", "same-chat", 99) == ESP_ERR_NOT_FOUND);
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_OK);
    assert(first_id != 99);
    live[99].live = true; live[99].owner = 1;
    atomic_store(&fail_commit, true);
    assert(claw_im_session_select(first, "web", "same-chat", 99) == ESP_FAIL);
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_FAIL);
    assert(claw_im_session_delete(first) == ESP_FAIL); // Retained object, not freed on flush failure.
    atomic_store(&fail_commit, false);
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_OK && first_id == 99);
    live[99].live = false;
    assert(claw_im_session_mark_closed(first, 99) == ESP_OK);
    prepare(first);
    assert(atomic_load(&created) == before + 1); // Stale ID is replaced once.
    prepare(first);
    assert(atomic_load(&created) == before + 1);
    atomic_store(&fail_open, true);
    before = atomic_load(&deleted);
    assert(claw_im_session_prepare_input(first, "web", "failing-open", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                         &input) == ESP_FAIL);
    assert(atomic_load(&deleted) == before + 1);
    atomic_store(&fail_open, false);
    const claw_execution_context_t command_ctx = {
        .source = CLAW_EXECUTION_CONSOLE, .principal = "console", .channel = "web", .chat_id = "same-chat"
    };
    char *message = malloc(CLAW_IM_SESSION_COMMAND_BYTES);
    assert(message);
    before = atomic_load(&created);
    assert(claw_im_session_command(first, &command_ctx, "/session new", message, 4096) == ESP_ERR_INVALID_SIZE);
    assert(atomic_load(&created) == before);
    assert(claw_im_session_command(first, &command_ctx, "/session new", message, CLAW_IM_SESSION_COMMAND_BYTES) == ESP_OK &&
           strstr(message, "Started a new session"));
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_OK);
    char command[64];
    snprintf(command, sizeof(command), "/session delete %u", first_id);
    assert(claw_im_session_command(first, &command_ctx, command, message, CLAW_IM_SESSION_COMMAND_BYTES) == ESP_OK &&
           strstr(message, "Cannot delete the current"));
    atomic_store(&long_list, true);
    assert(claw_im_session_command(first, &command_ctx, "/session list", message, CLAW_IM_SESSION_COMMAND_BYTES) == ESP_OK);
    assert(strlen(message) > 4096 && strstr(message, "3000000511"));
    atomic_store(&long_list, false);
    claw_execution_context_t denied = command_ctx;
    denied.source = CLAW_EXECUTION_MODEL;
    assert(claw_im_session_command(first, &denied, "/session new", message, CLAW_IM_SESSION_COMMAND_BYTES) == ESP_ERR_NOT_ALLOWED && !message[0]);
    free(message);
    assert(claw_im_session_delete(first) == ESP_OK);
    // Reject corruption without overwriting the persisted bytes.
    uint32_t magic = *(uint32_t *)stores[0].durable;
    *(uint32_t *)stores[0].durable = 0;
    claw_im_session_config_t config = {
        .agent = (void *)1, .bindings_namespace = "binding_a", .publish = publish, .publish_ctx = &a
    };
    first = NULL;
    assert(claw_im_session_create(&config, &first) == ESP_ERR_INVALID_STATE && !first);
    assert(*(uint32_t *)stores[0].durable == 0);
    *(uint32_t *)stores[0].durable = magic;
    first = make("binding_a", 1, &a);
    assert(claw_im_session_get_selected(first, "web", "same-chat", &first_id) == ESP_OK);
    assert(claw_im_session_delete(first) == ESP_OK);
    assert(claw_im_session_delete(second) == ESP_OK);
    first = make("capacity", 1, &a);
    for (unsigned i = 0; i < 32; ++i) {
        snprintf(command, sizeof(command), "chat-%u", i);
        assert(claw_im_session_select(first, "web", command, first_id) == ESP_OK);
    }
    assert(claw_im_session_select(first, "web", "one-more", 100) == ESP_ERR_NO_MEM);
    assert(claw_im_session_delete(first) == ESP_OK);
    for (unsigned i = 0; i < 8; ++i) {
        free(stores[i].durable);
        free(stores[i].staged);
    }
    free(a.text);
    free(b.text);
    puts("PASS: instance isolation, concurrent selection, NVS recovery/failure, pending input, complete commands and "
         "callback reentry");
    return 0;
}
