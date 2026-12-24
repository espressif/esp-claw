/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real catalog persistence on the test file system; Agent sessions come from the claw_agent double.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_agent_double.h"
#include "claw_im_catalog.h"
#include "im_test.h"
#include "unity.h"

#define CATALOG_HISTORY_MIN_BYTES 16384
#define CATALOG_PAGE_LIMIT        30
#define CATALOG_HOST              ((agent_host_handle_t)1)

typedef struct {
    char dir[IM_TEST_PATH_BYTES];
    char moved[IM_TEST_PATH_BYTES];
    char path[IM_TEST_PATH_BYTES];
    char corrupt[IM_TEST_PATH_BYTES + sizeof(".corrupt")];
    unsigned submits;
    bool fail_submit;
} catalog_fixture_t;

static catalog_fixture_t s_catalog;
static int s_notice_count;
static double s_notice_id;
static double s_notice_after;
static char s_notice_text[16];
static char s_notice_session[CLAW_SESSION_PUBLIC_ID_SIZE];

static void on_notice(const claw_im_catalog_notice_t *notice, void *ctx)
{
    (void)ctx;
    s_notice_count++;
    s_notice_id = notice->id;
    s_notice_after = notice->after;
    snprintf(s_notice_text, sizeof(s_notice_text), "%s", notice->text);
    snprintf(s_notice_session, sizeof(s_notice_session), "%s", notice->session);
}

static esp_err_t agent_create(agent_host_handle_t host, claw_agent_session_persistence_t persistence, uint32_t *out)
{
    (void)host;
    assert(persistence == CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT);
    return claw_agent_session_create(persistence, out);
}

static esp_err_t agent_open(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id)
{
    (void)host;
    assert(id && !strcmp(ctx->correlation_id, "client-id"));
    return ESP_OK;
}

static esp_err_t agent_remove(agent_host_handle_t host, uint32_t id)
{
    (void)host;
    return claw_agent_session_delete(id);
}

static esp_err_t agent_list(agent_host_handle_t host, uint32_t *ids, size_t capacity, size_t *count)
{
    (void)host;
    return claw_agent_session_list(ids, capacity, count);
}

static const im_test_agent_ops_t s_agent_ops = {
    .create = agent_create, .open = agent_open, .remove = agent_remove, .list = agent_list
};

// Web input must pass through the shared router ingress rather than a direct Agent submit.
static esp_err_t publish_input(const claw_event_t *event, void *ctx)
{
    (void)ctx;
    assert(event->session_id && !strcmp(event->source, "web") && !strcmp(event->event_type, "message"));
    assert(!strcmp(event->source_channel, "web") && !strcmp(event->chat_id, "web-ui"));
    assert(!strcmp(event->correlation_id, "client-id") && !strcmp(event->text, "hello"));
    assert(!strcmp(event->sender_id, "browser"));
    assert(event->request_id == (s_catalog.submits == 2 ? UINT32_MAX : 0));
    s_catalog.submits++;
    return s_catalog.fail_submit ? ESP_FAIL : ESP_OK;
}

static void begin(void)
{
    memset(&s_catalog, 0, sizeof(s_catalog));
    im_test_join_path(s_catalog.dir, "agent");
    im_test_join_path(s_catalog.moved, "moved");
    im_test_join_path(s_catalog.path, "agent/ui_sessions.json");
    snprintf(s_catalog.corrupt, sizeof(s_catalog.corrupt), "%s.corrupt", s_catalog.path);
    TEST_ASSERT_EQUAL(0, mkdir(s_catalog.dir, 0755));
    im_test_set_agent(&s_agent_ops);
}

static claw_im_catalog_handle_t open_catalog(void)
{
    const claw_im_catalog_config_t config = {.path = s_catalog.path, .agent = CATALOG_HOST, .publish_input = publish_input};
    claw_im_catalog_handle_t catalog = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create(&config, &catalog));
    TEST_ASSERT_NOT_NULL(catalog);
    return catalog;
}

static int page_size(claw_im_catalog_handle_t catalog, const char *channel)
{
    cJSON *page = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_list(catalog, channel, 0, CATALOG_PAGE_LIMIT, &page));
    int size = cJSON_GetArraySize(cJSON_GetObjectItem(page, "items"));
    cJSON_Delete(page);
    return size;
}

static void write_text(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL(strlen(text), fwrite(text, 1, strlen(text), file));
    TEST_ASSERT_EQUAL(0, fclose(file));
}

// An unusable catalog is set aside unchanged and replaced by an empty one.
static void expect_quarantined(const char *json)
{
    write_text(s_catalog.path, json);
    claw_im_catalog_handle_t catalog = open_catalog();
    TEST_ASSERT_EQUAL(0, page_size(catalog, "web"));
    TEST_ASSERT_NOT_EQUAL(0, access(s_catalog.path, F_OK));
    TEST_ASSERT_EQUAL(ENOENT, errno);
    FILE *file = fopen(s_catalog.corrupt, "rb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL(0, fseek(file, 0, SEEK_END));
    TEST_ASSERT_EQUAL(strlen(json), ftell(file));
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
}

static void count_notifications(void *ctx)
{
    ++*(unsigned *)ctx;
}

TEST_CASE("unchanged delivery notifies readers and retries only outstanding writes", "[im][catalog]")
{
    begin();
    claw_im_catalog_handle_t catalog = open_catalog();
    claw_im_session_info_t *info = calloc(1, sizeof(*info));
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create_session(catalog, info));
    uint32_t id = info->session_id;
    free(info);
    unsigned notifications = 0;
    claw_im_catalog_set_change_callback(catalog, count_notifications, &notifications);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, id, "processed"));
    TEST_ASSERT_EQUAL(0, rename(s_catalog.dir, s_catalog.moved));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, id, "processed"));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, id, "failed"));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, id, "failed"));
    TEST_ASSERT_EQUAL(2, notifications);
    TEST_ASSERT_EQUAL(0, rename(s_catalog.moved, s_catalog.dir));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, id, "failed"));
    TEST_ASSERT_EQUAL(3, notifications);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
}

TEST_CASE("catalog persists sessions, routes web input and holds failed writes until saved", "[im][catalog]")
{
    begin();
    atomic_store(&claw_agent_double.history_min_bytes, CATALOG_HISTORY_MIN_BYTES);
    claw_im_catalog_handle_t catalog = open_catalog();
    claw_im_session_info_t *first = calloc(1, sizeof(*first)), *second = calloc(1, sizeof(*second));
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create_session(catalog, first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create_session(catalog, second));
    TEST_ASSERT_NOT_EQUAL(first->session_id, second->session_id);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(first->id, second->id));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_note(catalog, first->session_id, "web", "web-ui", "你好，世界"));
    cJSON *page = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_list(catalog, "web", 0, 1, &page));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(page, "has_more")));
    cJSON *item = cJSON_GetArrayItem(cJSON_GetObjectItem(page, "items"), 0);
    TEST_ASSERT_EQUAL_STRING(first->id, cJSON_GetStringValue(cJSON_GetObjectItem(item, "session")));
    cJSON_Delete(page);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_rename(catalog, first->id, "renamed"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
    catalog = open_catalog();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_get(catalog, first->id, first));
    TEST_ASSERT_EQUAL_STRING("renamed", first->title);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_set_delivery(catalog, first->session_id, "failed"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_get(catalog, first->id, first));
    TEST_ASSERT_EQUAL_STRING("failed", first->delivery_state);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_submit(catalog, first, "hello", "client-id", "browser", 0));
    TEST_ASSERT_EQUAL(1, s_catalog.submits);
    s_catalog.fail_submit = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_catalog_submit(catalog, first, "hello", "client-id", "browser", 0));
    TEST_ASSERT_EQUAL(2, s_catalog.submits);
    s_catalog.fail_submit = false;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_submit(catalog, first, "hello", "client-id", "browser", UINT32_MAX));
    TEST_ASSERT_EQUAL(3, s_catalog.submits);
    // A large page is fetched once. A page over budget is a terminal error.
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, first->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    TEST_ASSERT_EQUAL(1, atomic_load(&claw_agent_double.history_reads));
    cJSON_Delete(page);
    atomic_store(&claw_agent_double.history_min_bytes, SIZE_MAX);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_catalog_read_history(catalog, first->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    TEST_ASSERT_NULL(page);
    TEST_ASSERT_EQUAL(2, atomic_load(&claw_agent_double.history_reads));
    // A failed durable update must keep failing reads until it is saved.
    TEST_ASSERT_EQUAL(0, rename(s_catalog.dir, s_catalog.moved));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_catalog_rename(catalog, first->id, "pending"));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_catalog_get(catalog, first->id, first));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog)); // A failed flush keeps the handle live.
    TEST_ASSERT_EQUAL(0, rename(s_catalog.moved, s_catalog.dir));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_get(catalog, first->id, first));
    TEST_ASSERT_EQUAL_STRING("pending", first->title);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete_session(catalog, first->id));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_catalog_get(catalog, first->id, first));
    TEST_ASSERT_EQUAL(0, page_size(catalog, "qq"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
    free(first);
    free(second);
}

TEST_CASE("catalog quarantines invalid numbers and empty files", "[im][catalog]")
{
    begin();
    const char *const cases[][2] = {{"1.5", "1"}, {"4294967296", "1"}, {"1e999", "1"},
        {"1", "0.5"}, {"1", "1e999"}, {"1", "9007199254740992"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char json[192];
        snprintf(json, sizeof(json), "[{\"session\":\"00000000000000000000000000000001\",\"session_id\":%s,\"activity_order\":%s}]",
                 cases[i][0], cases[i][1]);
        expect_quarantined(json);
    }
    expect_quarantined("");
    write_text(s_catalog.path, "[{\"session\":\"00000000000000000000000000000001\",\"session_id\":4294967295,\"activity_order\":9007199254740991}]");
    claw_im_catalog_handle_t catalog = open_catalog();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_catalog_note(catalog, UINT32_MAX, "web", "chat", "new"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
}

TEST_CASE("catalog stores web deliveries beside the transcript", "[im][catalog]")
{
    begin();
    claw_im_catalog_handle_t catalog = open_catalog();
    claw_im_session_info_t *first = calloc(1, sizeof(*first)), *second = calloc(1, sizeof(*second));
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create_session(catalog, first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_create_session(catalog, second));
    s_notice_count = 0;
    claw_im_catalog_set_notice_callback(catalog, on_notice, NULL);
    claw_im_gateway_message_t msg = {.channel = "local", .chat_id = "web-ui", .message = "ping"};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_catalog_deliver(catalog, &msg));
    msg.channel = "web";
    msg.chat_id = "other-chat";
    msg.session_id = first->session_id;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_catalog_deliver(catalog, &msg));
    msg.chat_id = "web-ui";
    msg.session_id = UINT32_MAX;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(0, s_notice_count);
    msg.session_id = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(1, s_notice_count);
    TEST_ASSERT_EQUAL(1, s_notice_id);
    TEST_ASSERT_EQUAL(0, s_notice_after);
    TEST_ASSERT_EQUAL_STRING("ping", s_notice_text);
    TEST_ASSERT_EQUAL_STRING(second->id, s_notice_session);

    cJSON *page = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, first->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    TEST_ASSERT_EQUAL(0, cJSON_GetArraySize(cJSON_GetObjectItem(page, "notices")));
    cJSON_Delete(page);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, second->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    cJSON *notices = cJSON_GetObjectItem(page, "notices");
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(notices));
    TEST_ASSERT_EQUAL_STRING("ping", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(notices, 0), "text")));
    TEST_ASSERT_EQUAL(0, cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(notices, 0), "after")));
    cJSON_Delete(page);

    // A native reply bypasses the transcript read even before the turn commits.
    unsigned refreshes = 0;
    claw_im_catalog_set_change_callback(catalog, count_notifications, &refreshes);
    claw_agent_double.history_json = "{\"messages\":[],\"total\":0,\"run_state\":\"running\"}";
    msg.session_id = first->session_id;
    msg.agent_output = true;
    msg.message = "early reply";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(1, s_notice_count);
    TEST_ASSERT_EQUAL(1, refreshes);
    msg.message = "ping";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(1, s_notice_count);
    TEST_ASSERT_EQUAL(2, refreshes);
    claw_agent_double.history_json = "{\"messages\":[{\"seq\":1,\"role\":\"assistant\",\"text\":\"ping\"}],\"total\":1,\"run_state\":\"idle\"}";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(1, s_notice_count);
    TEST_ASSERT_EQUAL(3, refreshes);
    claw_im_catalog_set_change_callback(catalog, NULL, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, first->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    TEST_ASSERT_EQUAL(0, cJSON_GetArraySize(cJSON_GetObjectItem(page, "notices")));
    cJSON_Delete(page);
    msg.agent_output = false;
    msg.message = "from first";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL_STRING(first->id, s_notice_session);
    // Unbound notifications are independent even when the last reply has the same text.
    msg.session_id = 0;
    msg.message = "ping";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL_STRING(second->id, s_notice_session);
    msg.message = "again";
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(4, s_notice_count);
    TEST_ASSERT_EQUAL_STRING("again", s_notice_text);
    TEST_ASSERT_EQUAL(1, s_notice_after);
    char extra[16];
    for (int i = 0; i < 31; i++) {
        snprintf(extra, sizeof(extra), "m%d", i);
        msg.message = extra;
        TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_deliver(catalog, &msg));
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, second->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    notices = cJSON_GetObjectItem(page, "notices");
    TEST_ASSERT_EQUAL(32, cJSON_GetArraySize(notices));
    TEST_ASSERT_EQUAL_STRING("again", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(notices, 0), "text")));
    TEST_ASSERT_EQUAL(1, cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(notices, 0), "after")));
    cJSON_Delete(page);

    char *oversized = malloc(8194);
    TEST_ASSERT_NOT_NULL(oversized);
    memset(oversized, 'x', 8193);
    oversized[8193] = 0;
    int stored = s_notice_count;
    msg.message = oversized;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_im_catalog_deliver(catalog, &msg));
    TEST_ASSERT_EQUAL(stored, s_notice_count);
    free(oversized);
    claw_im_catalog_set_notice_callback(catalog, NULL, NULL);

    char notice_file[IM_TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(notice_file, sizeof(notice_file), "%s/webim_notices/%s.json", s_catalog.dir, second->id) < (int)sizeof(notice_file));
    TEST_ASSERT_EQUAL(0, access(notice_file, F_OK));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete_session(catalog, second->id));
    TEST_ASSERT_NOT_EQUAL(0, access(notice_file, F_OK));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_delete(catalog));
    free(first);
    free(second);
}
