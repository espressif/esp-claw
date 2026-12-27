/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real IM bindings and commands on real NVS, with a scripted Agent Host per agent handle.
#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_im_session_command.h"
#include "im_test.h"
#include "nvs.h"
#include "unity.h"

#define BINDINGS_MAX_IDS       128
#define BINDINGS_AGENTS        3
#define BINDINGS_PREPARE_TASKS 8
#define BINDINGS_LONG_LIST     512
#define BINDINGS_LONG_LIST_ID0 UINT32_C(3000000000)
#define BINDINGS_CAPACITY      32
#define BINDINGS_SMALL_OUTPUT  4096
#define BINDINGS_MAX_TEXT      65536
#define BINDINGS_NVS_KEY       "bindings"
#define BINDINGS_STALE_ID      99
#define BINDINGS_UNKNOWN_ID    100

typedef struct {
    claw_im_session_handle_t h;
    unsigned count;
    char *text;
    uint32_t session, request;
    bool fail;
} capture_t;

typedef struct {
    struct {
        bool live;
        uintptr_t owner;
    } live[BINDINGS_MAX_IDS];
    unsigned next_id;
    atomic_bool fail_open, long_list;
    atomic_uint created, opened, deleted;
    claw_im_session_handle_t owners[BINDINGS_AGENTS];
} agent_t;

static agent_t s_agent;
static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;

// Agent callbacks run on preparing tasks; assert() instead of Unity.
static esp_err_t agent_create(agent_host_handle_t host, claw_agent_session_persistence_t persistence, uint32_t *out)
{
    (void)persistence;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    unsigned id = ++s_agent.next_id;
    assert(id < BINDINGS_MAX_IDS);
    s_agent.live[id].live = true;
    s_agent.live[id].owner = (uintptr_t)host;
    *out = id;
    atomic_fetch_add(&s_agent.created, 1);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

static esp_err_t agent_open(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id)
{
    (void)ctx;
    atomic_fetch_add(&s_agent.opened, 1);
    if (atomic_load(&s_agent.fail_open)) {
        return ESP_FAIL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool valid = id < BINDINGS_MAX_IDS && s_agent.live[id].live && s_agent.live[id].owner == (uintptr_t)host;
    xSemaphoreGive(s_lock);
    return valid ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t agent_remove(agent_host_handle_t host, uint32_t id)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    assert(id < BINDINGS_MAX_IDS && s_agent.live[id].live);
    s_agent.live[id].live = false;
    atomic_fetch_add(&s_agent.deleted, 1);
    xSemaphoreGive(s_lock);
    // Mirrors the application bridge; catches IM cleanup performed under its own mutex.
    return claw_im_session_forget(s_agent.owners[(uintptr_t)host], id);
}

static esp_err_t agent_list(agent_host_handle_t host, uint32_t *ids, size_t capacity, size_t *count)
{
    *count = 0;
    if (atomic_load(&s_agent.long_list)) {
        *count = BINDINGS_LONG_LIST;
        if (capacity < BINDINGS_LONG_LIST) {
            return ESP_ERR_INVALID_SIZE;
        }
        for (unsigned i = 0; i < BINDINGS_LONG_LIST; ++i) {
            ids[i] = BINDINGS_LONG_LIST_ID0 + i;
        }
        return ESP_OK;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (unsigned i = 1; i <= s_agent.next_id; ++i) {
        if (s_agent.live[i].live && s_agent.live[i].owner == (uintptr_t)host) {
            if (*count < capacity) {
                ids[*count] = i;
            }
            ++*count;
        }
    }
    xSemaphoreGive(s_lock);
    return *count > capacity ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static const im_test_agent_ops_t s_agent_ops = {
    .create = agent_create, .open = agent_open, .remove = agent_remove, .list = agent_list
};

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

static void begin(void)
{
    memset(&s_agent, 0, sizeof(s_agent));
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    }
    TEST_ASSERT_NOT_NULL(s_lock);
    im_test_set_agent(&s_agent_ops);
}

static claw_im_session_handle_t make(const char *name, unsigned agent, capture_t *capture)
{
    const claw_im_session_config_t config = {
        .agent = (void *)(uintptr_t)agent, .bindings_namespace = name, .publish = publish, .publish_ctx = capture
    };
    claw_im_session_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_create(&config, &h));
    capture->h = h;
    s_agent.owners[agent] = h;
    return h;
}

static void prepare(void *param)
{
    claw_im_session_input_t input;
    assert(claw_im_session_prepare_input(param, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &input) == ESP_OK);
    assert(input.session_id && !input.request_id);
}

static uint32_t prepared_input(claw_im_session_handle_t h, uint32_t *session_id)
{
    claw_im_session_input_t input;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_prepare_input(h, "web", "same-chat", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &input));
    if (session_id) {
        *session_id = input.session_id;
    }
    return input.request_id;
}

static esp_err_t publish_text(claw_im_session_handle_t h, const char *channel, const char *chat, const char *text)
{
    return claw_im_session_publish_message(h, "web", channel, chat, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, text, NULL, "message-id");
}

static void *read_blob(const char *name, size_t *size)
{
    nvs_handle_t handle;
    TEST_ASSERT_EQUAL(ESP_OK, nvs_open(name, NVS_READONLY, &handle));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_get_blob(handle, BINDINGS_NVS_KEY, NULL, size));
    void *blob = malloc(*size);
    TEST_ASSERT_NOT_NULL(blob);
    TEST_ASSERT_EQUAL(ESP_OK, nvs_get_blob(handle, BINDINGS_NVS_KEY, blob, size));
    nvs_close(handle);
    return blob;
}

static void write_blob(const char *name, const void *blob, size_t size)
{
    nvs_handle_t handle;
    TEST_ASSERT_EQUAL(ESP_OK, nvs_open(name, NVS_READWRITE, &handle));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(handle, BINDINGS_NVS_KEY, blob, size));
    TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(handle));
    nvs_close(handle);
}

TEST_CASE("bindings isolate agents, select once under concurrency and keep pending input", "[im][session]")
{
    begin();
    capture_t a = {0}, b = {0};
    claw_im_session_handle_t first = make("binding_a", 1, &a), second = make("binding_b", 2, &b);
    im_test_task_t tasks[BINDINGS_PREPARE_TASKS];
    for (unsigned i = 0; i < BINDINGS_PREPARE_TASKS; ++i) {
        im_test_task_start(&tasks[i], prepare, first);
    }
    for (unsigned i = 0; i < BINDINGS_PREPARE_TASKS; ++i) {
        im_test_task_join(&tasks[i]);
    }
    TEST_ASSERT_EQUAL(1, atomic_load(&s_agent.created));
    prepare(second);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_agent.created));
    uint32_t first_id, second_id, request = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &first_id));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(second, "web", "same-chat", &second_id));
    TEST_ASSERT_NOT_EQUAL(first_id, second_id);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_note_input_request(first, "web", "same-chat", first_id, UINT32_MAX));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_input_request(first, "web", "same-chat", first_id, &request));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, request);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_input_request(first, "web", "same-chat", second_id, &request));
    TEST_ASSERT_EQUAL(0, request);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, prepared_input(first, NULL));
    TEST_ASSERT_EQUAL(0, prepared_input(second, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_clear_input_request(first, first_id, 54));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, prepared_input(first, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, publish_text(first, "web", "same-chat", "确认 1234"));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, a.request);
    TEST_ASSERT_EQUAL_STRING("确认 1234", a.text);
    // Pending input is volatile; the binding itself survives a restart.
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    first = make("binding_a", 1, &a);
    uint32_t restored;
    TEST_ASSERT_EQUAL(0, prepared_input(first, &restored));
    TEST_ASSERT_EQUAL(first_id, restored);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_agent.created));
    TEST_ASSERT_EQUAL(ESP_OK, publish_text(first, "web", "same-chat", "<&>"));
    TEST_ASSERT_NOT_NULL(strstr(a.text, "&lt;&amp;&gt;"));
    TEST_ASSERT_EQUAL(first_id, a.session);
    unsigned before = atomic_load(&s_agent.created);
    TEST_ASSERT_EQUAL(ESP_OK, publish_text(first, "web", "command-chat", "/session list"));
    TEST_ASSERT_EQUAL(0, a.session);
    TEST_ASSERT_EQUAL_STRING("/session list", a.text);
    TEST_ASSERT_EQUAL(before, atomic_load(&s_agent.created));
    a.fail = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, publish_text(first, "web", "same-chat", "one delivery attempt"));
    a.fail = false;
    char *large = malloc(BINDINGS_MAX_TEXT + 1);
    TEST_ASSERT_NOT_NULL(large);
    memset(large, '<', BINDINGS_MAX_TEXT);
    large[BINDINGS_MAX_TEXT] = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, publish_text(first, "web", "same-chat", large));
    free(large);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, publish_text(first, "channel-name-that-is-too-long", "chat", "bad route"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(second));
    free(a.text);
    free(b.text);
}

TEST_CASE("bindings keep failed commits pending, replace stale ids and return complete commands", "[im][session]")
{
    begin();
    capture_t a = {0};
    claw_im_session_handle_t first = make("binding_a", 1, &a);
    prepare(first);
    uint32_t selected;
    unsigned before = atomic_load(&s_agent.created);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_session_select(first, "web", "same-chat", BINDINGS_STALE_ID));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &selected));
    TEST_ASSERT_NOT_EQUAL(BINDINGS_STALE_ID, selected);
    s_agent.live[BINDINGS_STALE_ID].live = true;
    s_agent.live[BINDINGS_STALE_ID].owner = 1;
    im_test_fail_nvs_commit(true);
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_session_select(first, "web", "same-chat", BINDINGS_STALE_ID));
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_session_get_selected(first, "web", "same-chat", &selected));
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_session_delete(first)); // Retained object, not freed on flush failure.
    im_test_fail_nvs_commit(false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &selected));
    TEST_ASSERT_EQUAL(BINDINGS_STALE_ID, selected);
    s_agent.live[BINDINGS_STALE_ID].live = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_mark_closed(first, BINDINGS_STALE_ID));
    prepare(first);
    TEST_ASSERT_EQUAL(before + 1, atomic_load(&s_agent.created)); // Stale ID is replaced once.
    prepare(first);
    TEST_ASSERT_EQUAL(before + 1, atomic_load(&s_agent.created));
    atomic_store(&s_agent.fail_open, true);
    unsigned deleted = atomic_load(&s_agent.deleted);
    claw_im_session_input_t input;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_session_prepare_input(first, "web", "failing-open", CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &input));
    TEST_ASSERT_EQUAL(deleted + 1, atomic_load(&s_agent.deleted));
    atomic_store(&s_agent.fail_open, false);

    const claw_execution_context_t command_ctx = {
        .source = CLAW_EXECUTION_CONSOLE, .principal = "console", .channel = "web", .chat_id = "same-chat"
    };
    char *message = malloc(CLAW_IM_SESSION_COMMAND_BYTES);
    TEST_ASSERT_NOT_NULL(message);
    before = atomic_load(&s_agent.created);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_session_command(first, &command_ctx, "/session new", message, BINDINGS_SMALL_OUTPUT));
    TEST_ASSERT_EQUAL(before, atomic_load(&s_agent.created));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_command(first, &command_ctx, "/session new", message, CLAW_IM_SESSION_COMMAND_BYTES));
    TEST_ASSERT_NOT_NULL(strstr(message, "Started a new session"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &selected));
    char command[64];
    snprintf(command, sizeof(command), "/session delete %" PRIu32, selected);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_command(first, &command_ctx, command, message, CLAW_IM_SESSION_COMMAND_BYTES));
    TEST_ASSERT_NOT_NULL(strstr(message, "Cannot delete the current"));
    atomic_store(&s_agent.long_list, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_command(first, &command_ctx, "/session list", message, CLAW_IM_SESSION_COMMAND_BYTES));
    TEST_ASSERT_GREATER_THAN(BINDINGS_SMALL_OUTPUT, strlen(message));
    TEST_ASSERT_NOT_NULL(strstr(message, "3000000511"));
    atomic_store(&s_agent.long_list, false);
    claw_execution_context_t denied = command_ctx;
    denied.source = CLAW_EXECUTION_MODEL;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, claw_im_session_command(first, &denied, "/session new", message, CLAW_IM_SESSION_COMMAND_BYTES));
    TEST_ASSERT_EQUAL(0, message[0]);
    free(message);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    free(a.text);
}

TEST_CASE("bindings refuse corrupt NVS without overwriting it and enforce capacity", "[im][session]")
{
    begin();
    capture_t a = {0};
    claw_im_session_handle_t first = make("binding_a", 1, &a);
    prepare(first);
    uint32_t selected, restored;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &selected));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    size_t size;
    uint32_t *blob = read_blob("binding_a", &size);
    TEST_ASSERT_GREATER_OR_EQUAL(sizeof(uint32_t), size);
    uint32_t magic = blob[0];
    blob[0] = 0;
    write_blob("binding_a", blob, size);
    free(blob);
    const claw_im_session_config_t config = {
        .agent = (void *)1, .bindings_namespace = "binding_a", .publish = publish, .publish_ctx = &a
    };
    first = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_im_session_create(&config, &first));
    TEST_ASSERT_NULL(first);
    blob = read_blob("binding_a", &size);
    TEST_ASSERT_EQUAL(0, blob[0]);
    blob[0] = magic;
    write_blob("binding_a", blob, size);
    free(blob);
    first = make("binding_a", 1, &a);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_get_selected(first, "web", "same-chat", &restored));
    TEST_ASSERT_EQUAL(selected, restored);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    first = make("capacity", 1, &a);
    char chat[32];
    for (unsigned i = 0; i < BINDINGS_CAPACITY; ++i) {
        snprintf(chat, sizeof(chat), "chat-%u", i);
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_select(first, "web", chat, selected));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_im_session_select(first, "web", "one-more", BINDINGS_UNKNOWN_ID));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(first));
    free(a.text);
}
