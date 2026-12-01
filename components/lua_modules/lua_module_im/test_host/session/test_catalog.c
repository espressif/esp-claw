/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* The test includes the module to exercise restart and failed-write recovery
 * without exposing private catalog state through production APIs. */
#include <assert.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../src/claw_im_catalog.c"
static claw_im_catalog_handle_t catalog;
static char catalog_path[256];

static const char *root;
static uint32_t live[16], next_id;
static size_t live_count, submits, history_calls;
static bool fail_submit;

esp_err_t claw_paths_join(claw_path_root_t kind, const char *suffix, char *out, size_t size)
{
    return snprintf(out, size, "%s/%s", root, suffix) < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

esp_err_t claw_agent_session_create(claw_agent_session_persistence_t persistence, uint32_t *out)
{
    assert(persistence == CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT);
    *out = ++next_id; live[live_count++] = *out; return ESP_OK;
}

esp_err_t claw_agent_session_list(uint32_t *out, size_t capacity, size_t *count)
{
    *count = live_count;
    if (capacity < live_count) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (live_count) {
        memcpy(out, live, live_count * sizeof(*live));
    }
    return ESP_OK;
}

esp_err_t claw_agent_session_delete(uint32_t id)
{
    for (size_t i = 0; i < live_count; i++) {
        if (live[i] == id) {
            memmove(live + i, live + i + 1, (live_count - i - 1)*sizeof(*live)); live_count--; return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t claw_agent_session_read_history(uint32_t id, size_t before, size_t limit, char *out, size_t size)
{
    history_calls++;
    if (size < 16384) {
        return ESP_ERR_INVALID_SIZE;
    }
    snprintf(out, size, "{\"messages\":[],\"total\":0,\"run_state\":\"idle\"}");
    return ESP_OK;
}

esp_err_t agent_host_session_open(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id)
{
    assert(h && id && !strcmp(ctx->correlation_id, "client-id")); return ESP_OK;
}

esp_err_t agent_host_session_submit(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id, const char *text)
{
    (void)h; (void)ctx; (void)id; (void)text;
    assert(false); return ESP_FAIL; // Web input must pass through the shared router ingress.
}

static esp_err_t publish_input(const claw_event_t *event, void *ctx)
{
    (void)ctx;
    assert(event->session_id && !strcmp(event->source, "web") && !strcmp(event->event_type, "message"));
    assert(!strcmp(event->source_channel, "web") && !strcmp(event->chat_id, "web-ui"));
    assert(!strcmp(event->correlation_id, "client-id") && !strcmp(event->text, "hello"));
    submits++;
    return fail_submit ? ESP_FAIL : ESP_OK;
}

esp_err_t agent_host_session_create(agent_host_handle_t h, const claw_execution_context_t *ctx, claw_agent_session_persistence_t p, uint32_t *out)
{
    return claw_agent_session_create(p, out);
}

esp_err_t agent_host_session_list(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t *ids, size_t capacity, size_t *count)
{
    return claw_agent_session_list(ids, capacity, count);
}

esp_err_t agent_host_session_delete(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id)
{
    return claw_agent_session_delete(id);
}

static void restart(void)
{
    claw_im_catalog_delete(catalog);
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t) {
        .path = catalog_path, .agent = (void *)1, .publish_input = publish_input
    }, &catalog) == ESP_OK);
}

/* An unusable catalog is set aside unchanged and replaced by an empty one. */
static void expect_quarantined(const char *json)
{
    char corrupt_path[sizeof(catalog_path) + sizeof(".corrupt")];
    snprintf(corrupt_path, sizeof(corrupt_path), "%s.corrupt", catalog_path);
    FILE *file = fopen(catalog_path, "wb"); assert(file); assert(fwrite(json, 1, strlen(json), file) == strlen(json)); fclose(file);
    claw_im_catalog_handle_t handle = NULL;
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t) {
        .path = catalog_path, .agent = (void*)1, .publish_input = publish_input
    }, &handle) == ESP_OK);
    assert(handle && cJSON_GetArraySize(handle->items) == 0 && handle->activity == 0);
    assert(access(catalog_path, F_OK) != 0 && errno == ENOENT);
    file = fopen(corrupt_path, "rb"); assert(file); assert(fseek(file, 0, SEEK_END) == 0 && ftell(file) == (long)strlen(json)); fclose(file);
    assert(claw_im_catalog_delete(handle) == ESP_OK);
}

static void invalid_numbers(void)
{
    const char *const cases[][2] = {{"1.5", "1"}, {"4294967296", "1"}, {"1e999", "1"},
        {"1", "0.5"}, {"1", "1e999"}, {"1", "9007199254740992"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char *json = NULL;
        assert(asprintf(&json, "[{\"session\":\"00000000000000000000000000000001\",\"session_id\":%s,\"activity_order\":%s}]", cases[i][0], cases[i][1]) > 0);
        expect_quarantined(json);
        free(json);
    }
    expect_quarantined("");
    FILE *file = fopen(catalog_path, "wb"); assert(file);
    fputs("[{\"session\":\"00000000000000000000000000000001\",\"session_id\":4294967295,\"activity_order\":9007199254740991}]", file); fclose(file);
    claw_im_catalog_handle_t handle = NULL;
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t) {
        .path = catalog_path, .agent = (void*)1, .publish_input = publish_input
    }, &handle) == ESP_OK);
    assert(claw_im_catalog_note(handle, UINT32_MAX, "web", "chat", "new") == ESP_ERR_INVALID_SIZE);
    assert(claw_im_catalog_delete(handle) == ESP_OK);
    assert(unlink(catalog_path) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2); root = argv[1];
    snprintf(catalog_path, sizeof(catalog_path), "%s/agent/ui_sessions.json", root);
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t) {
        .path = catalog_path, .agent = (void *)1, .publish_input = publish_input
    }, &catalog) == ESP_OK);
    claw_im_session_info_t *first = calloc(1, sizeof(*first)), *second = calloc(1, sizeof(*second));
    assert(first && second);
    assert(claw_im_catalog_create_session(catalog, first) == ESP_OK);
    assert(claw_im_catalog_create_session(catalog, second) == ESP_OK);
    assert(first->session_id != second->session_id && strcmp(first->id, second->id));
    assert(claw_im_catalog_note(catalog, first->session_id, "web", "web-ui", "你好，世界") == ESP_OK);
    cJSON *page = NULL;
    assert(claw_im_catalog_list(catalog, "web", 0, 1, &page) == ESP_OK);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(page, "has_more")));
    assert(!strcmp(str(cJSON_GetArrayItem(cJSON_GetObjectItem(page, "items"), 0), "session"), first->id));
    cJSON_Delete(page);
    assert(claw_im_catalog_rename(catalog, first->id, "renamed") == ESP_OK);
    restart();
    assert(claw_im_catalog_get(catalog, first->id, first) == ESP_OK && !strcmp(first->title, "renamed"));
    assert(claw_im_catalog_set_delivery(catalog, first->session_id, "failed") == ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id, first) == ESP_OK && !strcmp(first->delivery_state, "failed"));
    assert(claw_im_catalog_submit(catalog, first, "hello", "client-id") == ESP_OK && submits == 1);
    fail_submit = true;
    assert(claw_im_catalog_submit(catalog, first, "hello", "client-id") == ESP_FAIL && submits == 2);
    assert(claw_im_catalog_read_history(catalog, first->session_id, 0, 30, &page) == ESP_OK && history_calls == 2);
    cJSON_Delete(page);
    /* A failed durable update must keep failing reads until it is saved. */
    char path[512], moved[512];
    snprintf(path, sizeof(path), "%s/agent", root); snprintf(moved, sizeof(moved), "%s/moved", root);
    assert(rename(path, moved) == 0);
    assert(claw_im_catalog_rename(catalog, first->id, "pending") != ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id, first) != ESP_OK);
    assert(claw_im_catalog_delete(catalog) != ESP_OK); /* Failed flush keeps the handle live. */
    assert(rename(moved, path) == 0);
    assert(claw_im_catalog_get(catalog, first->id, first) == ESP_OK && !strcmp(first->title, "pending"));
    assert(claw_im_catalog_delete_session(catalog, first->id) == ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id, first) == ESP_ERR_NOT_FOUND);
    assert(claw_im_catalog_list(catalog, "qq", 0, 30, &page) == ESP_OK && cJSON_GetArraySize(cJSON_GetObjectItem(page, "items")) == 0);
    cJSON_Delete(page);
    claw_im_catalog_delete(catalog);
    invalid_numbers();
    free(first); free(second);
    puts("PASS: IM catalog persistence, pagination, native Agent service, history growth, deletion and write failures");
    return 0;
}
