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
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_submit(catalog, first, "hello", "client-id"));
    TEST_ASSERT_EQUAL(1, s_catalog.submits);
    s_catalog.fail_submit = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_catalog_submit(catalog, first, "hello", "client-id"));
    TEST_ASSERT_EQUAL(2, s_catalog.submits);
    // The first history buffer is below the double's minimum, so the catalog must grow it once.
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_catalog_read_history(catalog, first->session_id, 0, CATALOG_PAGE_LIMIT, &page));
    TEST_ASSERT_EQUAL(2, atomic_load(&claw_agent_double.history_reads));
    cJSON_Delete(page);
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
