/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real destination replacement and failed-transfer preservation; no filesystem success stubs.
#include "claw_im_attachment.h"
#include "claw_paths.h"
#include "esp_http_client.h"
#include "cJSON.h"
#include <assert.h>
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *data_root;
const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? data_root : NULL;
}

static atomic_llong now = 1000;
static atomic_uint random_id = 1, active, requests;
static atomic_bool cancelled, collide;
int64_t esp_timer_get_time(void)
{
    return atomic_load(&now);
}

uint32_t esp_random(void)
{
    return atomic_load(&collide) ? 1 : atomic_fetch_add(&random_id, 1);
}

static bool stop(void *ctx)
{
    (void)ctx;
    return atomic_load(&cancelled);
}

enum { GOOD, BAD_STATUS, REDIRECT, EMPTY, INCOMPLETE, SDK_FAIL, INIT_FAIL, CANCEL, DEADLINE, OWN_DEADLINE, HEADER_LIMIT, BAD_MIME, DUPLICATE_MIME, AUTH_FAIL };
static int scenario;
static const unsigned char body[] = {'a', 0, 'b', 'c', 'd', 'e'};
struct host_http_t {
    esp_http_client_config_t config;
    bool closed;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect && config->crt_bundle_attach);
    assert(config->timeout_ms > 0 && config->timeout_ms <= 2000);
    if (scenario == INIT_FAIL) {
        return NULL;
    }
    esp_http_client_handle_t client = calloc(1, sizeof(*client)); assert(client);
    client->config = *config; atomic_fetch_add(&active, 1); return client;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    assert(client);
    atomic_fetch_sub(&active, 1);
    free(client);
    return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    assert(!c->closed);
    // The SDK delivers DISCONNECTED synchronously before marking itself closed.
    esp_http_client_event_t event = {.client = c, .user_data = c->config.user_data,
                                     .event_id = HTTP_EVENT_DISCONNECTED
                                    };
    assert(c->config.event_handler(&event) == ESP_OK);
    c->closed = true;
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    (void)c;
    assert(!strcmp(key, "Authorization") && !strcmp(value, "Bearer secret"));
    return scenario == AUTH_FAIL ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    atomic_fetch_add(&requests, 1);
    esp_http_client_event_t event = {.client = c, .user_data = c->config.user_data, .event_id = HTTP_EVENT_ON_HEADER,
                                     .header_key = "Content-Type", .header_value = "application/octet-stream"
                                    };
    if (scenario == BAD_MIME) {
        event.header_value = "text/bad\r\nvalue";
    }
    (void)c->config.event_handler(&event);
    if (scenario == BAD_MIME) {
        assert(c->closed);
        return ESP_OK;
    }
    if (scenario == HEADER_LIMIT) {
        char *large = malloc(9001); assert(large); memset(large, 'h', 9000); large[9000] = 0;
        event.header_value = large; (void)c->config.event_handler(&event); free(large);
        assert(c->closed); return ESP_OK;
    }
    if (scenario == DUPLICATE_MIME) {
        event.header_value = "image/png";
        (void)c->config.event_handler(&event);
        assert(c->closed); return ESP_OK;
    }
    if (scenario == EMPTY) {
        return ESP_OK;
    }
    event.event_id = HTTP_EVENT_ON_DATA; event.data = (void *)body; event.data_len = 3;
    (void)c->config.event_handler(&event);
    if (scenario == SDK_FAIL) {
        return ESP_FAIL;
    }
    if (scenario == CANCEL) {
        atomic_store(&cancelled, true);
    }
    if (scenario == DEADLINE) {
        atomic_store(&now, 10000);
    }
    if (scenario == OWN_DEADLINE) {
        atomic_store(&now, 31000000);
    }
    event.data = (void *)(body + 3);
    esp_err_t err = c->config.event_handler(&event);
    // Model an unending body: callback return values cannot stop its next read.
    if (err != ESP_OK) {
        assert(c->closed);
    }
    return ESP_OK; // Intentionally ignores callback errors to test sticky failures.
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    (void)c;
    return scenario == BAD_STATUS ? 500 : scenario == REDIRECT ? 302 : 200;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    (void)c;
    return scenario != INCOMPLETE;
}

static esp_err_t download(const char *url, const char *path, size_t limit,
                          const claw_im_gateway_control_t *control, size_t *bytes)
{
    claw_im_attachment_download_result_t result;
    esp_err_t err = claw_im_attachment_download(&(claw_im_attachment_download_config_t) {
        .url = url, .path = path, .max_bytes = limit, .control = control
    }, &result);
    *bytes = result.size_bytes;
    return err;
}

static void contents(const char *path, const void *expected, size_t size)
{
    FILE *file = fopen(path, "rb"); assert(file);
    void *bytes = malloc(size + 1); assert(bytes);
    assert(fread(bytes, 1, size + 1, file) == size && !memcmp(bytes, expected, size));
    assert(!fclose(file)); free(bytes);
}

static void no_parts(const char *directory)
{
    DIR *dir = opendir(directory); assert(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        assert(!strstr(entry->d_name, ".part"));
    }
    closedir(dir);
}

static void paths(const char *root, char *directory, char *name, char *path)
{
    char extension[CLAW_IM_ATTACHMENT_EXT_BYTES], url[64], other_dir[256], other_name[96], other_path[256];
    claw_im_attachment_guess_extension("https://cdn/x.jpg?leak=/wrong/path", NULL, NULL, extension);
    assert(!strcmp(extension, ".jpg"));
    claw_im_attachment_guess_extension(NULL, "bad.abcdefgh", "audio/silk", extension);
    assert(!strcmp(extension, ".silk"));
    claw_im_attachment_guess_extension(NULL, "bad.../../file", NULL, extension);
    assert(!strcmp(extension, ".bin"));
    assert(!claw_im_attachment_normalize_url("//cdn/too-long-for-output", url, 8));
    assert(claw_im_attachment_normalize_url("//cdn/image", url, sizeof(url)) && !strcmp(url, "https://cdn/image"));
    assert(!claw_im_attachment_normalize_url("https://user:pass@cdn/image", url, sizeof(url)));
    assert(claw_im_attachment_build_saved_paths(root, "test", "../a", "message", "image", ".png",
                                                directory, 256, name, 96, path, 256) == ESP_OK);
    assert(!strstr(directory, ".."));
    assert(claw_im_attachment_build_saved_paths(root, "test", ".._a", "message", "image", ".png",
                                                other_dir, sizeof(other_dir), other_name, sizeof(other_name), other_path, sizeof(other_path)) == ESP_OK);
    assert(strcmp(directory, other_dir));
    assert(claw_im_attachment_build_saved_paths(root, "../escape", "chat", "message", "image", ".png",
                                                other_dir, sizeof(other_dir), other_name, sizeof(other_name), other_path, sizeof(other_path)) == ESP_ERR_INVALID_ARG);
    assert(claw_im_attachment_build_saved_paths(root, "test", "chat", "message", "image", ".jpg/..",
                                                other_dir, sizeof(other_dir), other_name, sizeof(other_name), other_path, sizeof(other_path)) == ESP_ERR_INVALID_ARG);
}

typedef struct {
    const char *path;
    unsigned char *bytes;
} writer_t;
static void *write_file(void *arg)
{
    writer_t *writer = arg;
    assert(claw_im_attachment_save_buffer_to_file(writer->path, writer->bytes, 8192, NULL) == ESP_OK);
    return NULL;
}

static int allocations_before_fail;
static size_t live_allocations;
static void *allocate(size_t size)
{
    if (!allocations_before_fail--) {
        return NULL;
    }
    void *ptr = malloc(size); if (ptr) ++live_allocations; return ptr;
}

static void release(void *ptr)
{
    if (ptr) {
        assert(live_allocations);
        --live_allocations;
        free(ptr);
    }
}

static void metadata(const char *directory, const char *name, const char *path)
{
    claw_im_attachment_payload_config_t config = {.platform = "test", .attachment_kind = "image", .saved_path = path,
                                                  .saved_dir = directory, .saved_name = name, .size_bytes = 6, .saved_at_ms = INT64_C(9007199254740993),
                                                  .source_key = "platform_file_id", .source_value = "remote-id"
                                                 };
    char *json = NULL; assert(claw_im_attachment_build_payload_json(&config, &json) == ESP_OK && json);
    cJSON *root = cJSON_Parse(json); assert(root); free(json);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(root, "saved_at_ms")), "9007199254740993"));
    cJSON_Delete(root);
    config.source_key = "saved_path";
    assert(claw_im_attachment_build_payload_json(&config, &json) == ESP_ERR_INVALID_ARG && !json); config.source_key = "platform_file_id";
    char *caption = malloc(20001); assert(caption); memset(caption, 1, 20000); caption[20000] = 0;
    config.caption = caption; assert(claw_im_attachment_build_payload_json(&config, &json) == ESP_ERR_INVALID_SIZE && !json); memset(caption, '\n', 20000);
    assert(claw_im_attachment_build_payload_json(&config, &json) == ESP_OK && strlen(json) < 65536);
    free(json); config.caption = NULL; free(caption);
    bool success = false;
    for (int limit = 0; limit < 100; ++limit) {
        allocations_before_fail = limit;
        cJSON_Hooks hooks = {.malloc_fn = allocate, .free_fn = release}; cJSON_InitHooks(&hooks);
        esp_err_t err = claw_im_attachment_build_payload_json(&config, &json);
        assert(err == ESP_OK || err == ESP_ERR_NO_MEM);
        if (json) {
            success = true;
            release(json);
        }
        assert(!live_allocations);
        cJSON_InitHooks(NULL);
        if (success) {
            break;
        }
    }
    assert(success);
}

int main(int argc, char **argv)
{
    assert(argc == 2); data_root = argv[1];
    char root[256], directory[256], name[96], path[256], collision[300];
    snprintf(root, sizeof(root), "%s/inbox", data_root);
    paths(root, directory, name, path);
    const unsigned char original[] = "previous destination";
    assert(claw_im_attachment_save_buffer_to_file(path, original, sizeof(original), NULL) == ESP_OK);
    size_t bytes;
    const claw_im_gateway_control_t control = {.stop_requested = stop, .deadline_us = 9000};
    const int cases[] = {BAD_STATUS, REDIRECT, EMPTY, INCOMPLETE, SDK_FAIL, INIT_FAIL, CANCEL, DEADLINE, OWN_DEADLINE, HEADER_LIMIT, BAD_MIME, DUPLICATE_MIME};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        scenario = cases[i]; atomic_store(&cancelled, false); atomic_store(&now, 1000); bytes = 999;
        esp_err_t err = download("https://cdn/file?token=secret", path, 32,
                                 scenario == OWN_DEADLINE ? NULL : &control, &bytes);
        assert(err != ESP_OK && !bytes && !atomic_load(&active));
        if (scenario == CANCEL) {
            assert(err == CLAW_IM_ERR_CANCELLED);
        }
        if (scenario == DEADLINE || scenario == OWN_DEADLINE) {
            assert(err == ESP_ERR_TIMEOUT);
        }
        if (scenario == HEADER_LIMIT) {
            assert(err == ESP_ERR_INVALID_SIZE);
        }
        contents(path, original, sizeof(original)); no_parts(directory);
    }
    atomic_store(&now, 1000); atomic_store(&cancelled, false); scenario = GOOD;
    assert(download("https://cdn/file", path, 4, NULL, &bytes) == ESP_ERR_INVALID_SIZE);
    contents(path, original, sizeof(original)); no_parts(directory);
    assert(download("https://cdn/file", path, sizeof(body), NULL, &bytes) == ESP_OK);
    assert(bytes == sizeof(body)); contents(path, body, sizeof(body)); no_parts(directory);
    claw_im_attachment_download_config_t authenticated = {
        .url = "https://cdn/file", .path = path, .max_bytes = 32, .authorization = "Bearer secret"
    };
    claw_im_attachment_download_result_t result;
    assert(claw_im_attachment_download(&authenticated, &result) == ESP_OK);
    assert(result.size_bytes == sizeof(body) && !strcmp(result.mime, "application/octet-stream"));
    unsigned before = atomic_load(&requests);
    authenticated.authorization = "Bearer invalid\r\nheader";
    assert(claw_im_attachment_download(&authenticated, &result) == ESP_ERR_INVALID_ARG);
    authenticated.authorization = "Bearer secret"; authenticated.url = "http://cdn/file";
    assert(claw_im_attachment_download(&authenticated, &result) == ESP_ERR_INVALID_ARG);
    authenticated.url = "https://cdn/file"; scenario = AUTH_FAIL;
    assert(claw_im_attachment_download(&authenticated, &result) == ESP_FAIL);
    assert(atomic_load(&requests) == before && !atomic_load(&active));
    contents(path, body, sizeof(body)); no_parts(directory); scenario = GOOD;
    atomic_store(&cancelled, true); unsigned calls = atomic_load(&requests);
    assert(download("https://cdn/file", path, 32, &control, &bytes) == CLAW_IM_ERR_CANCELLED);
    assert(atomic_load(&requests) == calls); contents(path, body, sizeof(body)); no_parts(directory);
    atomic_store(&cancelled, false);
    assert(claw_im_attachment_save_buffer_to_file(path, body, CLAW_IM_ATTACHMENT_MAX_BYTES + 1, NULL) == ESP_ERR_INVALID_SIZE);
    assert(claw_im_attachment_save_buffer_to_file("/outside/data/file", body, sizeof(body), NULL) == ESP_ERR_INVALID_ARG);
    snprintf(collision, sizeof(collision), "%s/.im-00000001.part", directory);
    FILE *file = fopen(collision, "wb"); assert(file); fputs("keep", file); fclose(file);
    atomic_store(&collide, true);
    assert(claw_im_attachment_save_buffer_to_file(path, body, sizeof(body), NULL) == ESP_ERR_INVALID_STATE);
    contents(collision, "keep", 4); unlink(collision); atomic_store(&collide, false);
    // A real file-size limit injects a buffered write/flush failure, preserving the old file.
    struct rlimit old_limit, small_limit; assert(!getrlimit(RLIMIT_FSIZE, &old_limit)); small_limit = old_limit;
    small_limit.rlim_cur = 1; signal(SIGXFSZ, SIG_IGN); assert(!setrlimit(RLIMIT_FSIZE, &small_limit));
    assert(claw_im_attachment_save_buffer_to_file(path, original, sizeof(original), NULL) == ESP_FAIL);
    assert(!setrlimit(RLIMIT_FSIZE, &old_limit)); contents(path, body, sizeof(body)); no_parts(directory);
    writer_t a = {.path = path, .bytes = malloc(8192)}, b = {.path = path, .bytes = malloc(8192)};
    assert(a.bytes && b.bytes); memset(a.bytes, 'a', 8192); memset(b.bytes, 'b', 8192);
    pthread_t one, two; assert(!pthread_create(&one, NULL, write_file, &a)); assert(!pthread_create(&two, NULL, write_file, &b));
    assert(!pthread_join(one, NULL)); assert(!pthread_join(two, NULL));
    file = fopen(path, "rb"); assert(file); int first = fgetc(file); fclose(file);
    assert(first == 'a' || first == 'b'); contents(path, first == 'a' ? a.bytes : b.bytes, 8192);
    free(a.bytes); free(b.bytes); no_parts(directory); metadata(directory, name, path);
    puts("PASS: attachment boundaries, atomic commit/failure, SDK sticky errors, cancellation and metadata OOM");
}
