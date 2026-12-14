/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_pkg_fakes.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "claw_test_runner.h"
#include "claw_utils_file.h"
#include "esp_rom_crc.h"
#include "psa/crypto.h"
#include "unity.h"

#define FAKE_CHUNK_BYTES 700
#define FAKE_SHA_BYTES   32
#define FAKE_TREE_DEPTH  8

static const claw_bundle_limits_t s_limits = {
    .max_files = 16, .max_file_bytes = 64 * 1024, .max_total_bytes = 256 * 1024, .max_table_bytes = 8 * 1024,
};

void fake_path(char *out, size_t size, const char *relative)
{
    TEST_ASSERT_LESS_THAN(size, snprintf(out, size, "%s/%s", claw_test_runner_root(), relative));
}

void fake_write_file(const char *path, const char *text)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_utils_file_make_parent_dirs(path));
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    TEST_ASSERT_EQUAL(strlen(text), fwrite(text, 1, strlen(text), file));
    TEST_ASSERT_EQUAL(0, fclose(file));
}

/* --- Server --- */

void fake_pack(const char *directory, uint8_t **out, size_t *size)
{
    const claw_bundle_packer_config_t config = {.directory = directory, .limits = s_limits};
    claw_bundle_packer_handle_t packer = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_bundle_packer_create(&config, &packer));
    *size = claw_bundle_packer_size(packer);
    *out = malloc(*size);
    TEST_ASSERT_NOT_NULL(*out);
    size_t offset = 0, length = 0;
    do {
        TEST_ASSERT_EQUAL(ESP_OK, claw_bundle_packer_read(packer, *out + offset, *size - offset, &length));
        offset += length;
    } while (length);
    TEST_ASSERT_EQUAL(*size, offset);
    claw_bundle_packer_delete(packer);
}

static void sha256_hex(const uint8_t *data, size_t size, char out[CLAW_BUNDLE_SHA256_HEX_LEN + 1])
{
    uint8_t digest[FAKE_SHA_BYTES];
    size_t length = 0;
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_crypto_init());
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_hash_compute(PSA_ALG_SHA_256, data, size, digest, sizeof(digest), &length));
    for (size_t i = 0; i < sizeof(digest); ++i) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
}

void fake_server_publish(fake_server_t *server, const char *id, const char *version_id, const char *version,
                         const char *source_dir)
{
    fake_release_t *release = NULL;
    for (size_t i = 0; i < server->count && !release; ++i) {
        if (!strcmp(server->releases[i].id, id)) {
            release = &server->releases[i];
            free(release->bundle);
        }
    }
    if (!release) {
        TEST_ASSERT_LESS_THAN(FAKE_MAX_RELEASES, server->count);
        release = &server->releases[server->count++];
    }
    memset(release, 0, sizeof(*release));
    strlcpy(release->id, id, sizeof(release->id));
    strlcpy(release->version_id, version_id, sizeof(release->version_id));
    strlcpy(release->version, version, sizeof(release->version));
    fake_pack(source_dir, &release->bundle, &release->size);
    sha256_hex(release->bundle, release->size, release->sha256);
}

void fake_server_clear(fake_server_t *server)
{
    for (size_t i = 0; i < server->count; ++i) {
        free(server->releases[i].bundle);
    }
    free(server->uploaded);
    memset(server, 0, sizeof(*server));
}

static fake_release_t *find_release(fake_server_t *server, const char *id, size_t length)
{
    for (size_t i = 0; i < server->count; ++i) {
        if (strlen(server->releases[i].id) == length && !strncmp(server->releases[i].id, id, length)) {
            return &server->releases[i];
        }
    }
    return NULL;
}

static cJSON *release_json(const fake_release_t *release)
{
    char url[FAKE_PATH_BYTES];
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "runtime_id", release->id);
    cJSON_AddStringToObject(item, "project_id", "project-1");
    cJSON_AddStringToObject(item, "version_id", release->version_id);
    cJSON_AddStringToObject(item, "version", release->version);
    cJSON_AddStringToObject(item, "display_name", "Demo");
    cJSON_AddStringToObject(item, "description", "demo");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(item, "description_i18n"), "zh-cn", "演示");
    cJSON_AddNumberToObject(item, "bundle_size", (double)release->size);
    cJSON_AddStringToObject(item, "sha256", release->sha256);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(item, "owner"), "handle", "tester");
    snprintf(url, sizeof(url), "%s/%s/%s.espbundle", FAKE_FILES_URL, release->id, release->version_id);
    cJSON_AddStringToObject(item, "bundle_url", url);
    snprintf(url, sizeof(url), "%s/api/v1/icons/%s", FAKE_SERVER_URL, release->version_id);
    cJSON_AddStringToObject(item, "icon_url", url);
    return item;
}

static esp_err_t respond(const claw_pkg_sink_t *sink, int status, const void *body, size_t size, size_t drop_after)
{
    esp_err_t err = sink->begin(sink->ctx, status, (int64_t)size);
    const uint8_t *bytes = body;
    for (size_t sent = 0; err == ESP_OK && sent < size;) {
        if (drop_after && sent >= drop_after) {
            return ESP_FAIL; // Simulated connection loss.
        }
        size_t chunk = size - sent < FAKE_CHUNK_BYTES ? size - sent : FAKE_CHUNK_BYTES;
        err = sink->data(sink->ctx, bytes + sent, chunk);
        sent += chunk;
    }
    return err;
}

static esp_err_t respond_status(const claw_pkg_sink_t *sink, int status, cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!text) {
        return ESP_ERR_NO_MEM; // Runs on the package worker, where Unity assertions cannot unwind.
    }
    esp_err_t err = respond(sink, status, text, strlen(text), 0);
    free(text);
    return err;
}

static esp_err_t respond_json(const claw_pkg_sink_t *sink, cJSON *json)
{
    return respond_status(sink, 200, json);
}

static esp_err_t respond_error(const claw_pkg_sink_t *sink, int status, const char *code)
{
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "error", code);
    cJSON_AddStringToObject(json, "message", code);
    return respond_status(sink, status, json);
}

static esp_err_t serve_bundle(fake_server_t *server, const char *path, uint64_t offset, const claw_pkg_sink_t *sink)
{
    const char *slash = strchr(path, '/');
    fake_release_t *release = slash ? find_release(server, path, (size_t)(slash - path)) : NULL;
    if (!release) {
        return respond(sink, 404, "", 0, 0);
    }
    ++server->bundle_requests;
    server->ranged_requests += offset > 0;
    uint8_t *body = malloc(release->size);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(body, release->bundle, release->size);
    if (server->corrupt) {
        body[release->size - 1] ^= 0x01;
    }
    size_t drop = server->drop_after;
    server->drop_after = 0;
    esp_err_t err = offset && !server->ignore_range ?
                    respond(sink, 206, body + offset, release->size - (size_t)offset, drop) :
                    respond(sink, 200, body, release->size, drop);
    free(body);
    return err;
}

static esp_err_t fake_get(void *ctx, const char *url, uint64_t offset, const claw_pkg_sink_t *sink)
{
    fake_server_t *server = ctx;
    static const char projects[] = FAKE_SERVER_URL "/api/v1/projects?";
    static const char packages[] = FAKE_SERVER_URL "/api/v1/packages/app/";
    static const char icons[] = FAKE_SERVER_URL "/api/v1/icons/";
    static const char files[] = FAKE_FILES_URL "/";
    if (!strncmp(url, projects, strlen(projects))) {
        cJSON *root = cJSON_CreateObject();
        cJSON *items = cJSON_AddArrayToObject(root, "items");
        for (size_t i = 0; strstr(url, "kind=app") && i < server->count; ++i) {
            cJSON_AddItemToArray(items, release_json(&server->releases[i]));
        }
        cJSON_AddNumberToObject(root, "page", 1);
        cJSON_AddNumberToObject(root, "total", cJSON_GetArraySize(items));
        cJSON_AddBoolToObject(root, "has_more", false);
        return respond_json(sink, root);
    }
    if (!strncmp(url, packages, strlen(packages))) {
        const char *id = url + strlen(packages);
        fake_release_t *release = find_release(server, id, strlen(id));
        return release ? respond_json(sink, release_json(release)) : respond(sink, 404, "{}", 2, 0);
    }
    if (!strncmp(url, icons, strlen(icons))) {
        static const char png[] = "\x89PNG\r\n\x1a\nicon";
        return respond(sink, 200, png, sizeof(png) - 1, 0);
    }
    if (!strncmp(url, files, strlen(files))) {
        return serve_bundle(server, url + strlen(files), offset, sink);
    }
    return respond(sink, 404, "", 0, 0);
}

/* --- Author API --- */

static esp_err_t read_body(const claw_pkg_request_t *request, uint8_t **out, size_t *size)
{
    *out = NULL;
    *size = 0;
    const claw_pkg_body_t *body = request->body;
    if (!body) {
        return ESP_OK;
    }
    uint8_t *data = malloc(body->length + 1);
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    size_t length = 0;
    esp_err_t err = ESP_OK;
    while (err == ESP_OK && *size < body->length) {
        err = body->read(body->ctx, data + *size, body->length - *size < FAKE_CHUNK_BYTES ?
                         body->length - *size : FAKE_CHUNK_BYTES, &length);
        *size += length;
        err = err == ESP_OK && !length ? ESP_ERR_INVALID_SIZE : err;
    }
    data[*size] = 0;
    if (err != ESP_OK) {
        free(data);
        return err;
    }
    *out = data;
    return ESP_OK;
}

static const char *field(const cJSON *json, const char *key)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(json, key));
    return text ? text : "";
}

static esp_err_t serve_token(fake_server_t *server, const cJSON *body, const claw_pkg_sink_t *sink)
{
    if (strcmp(field(body, "device_code"), FAKE_TOKEN "device")) {
        return respond_error(sink, 400, "invalid_grant");
    }
    size_t count = strlen(server->auth_answers);
    char answer = server->auth_answers[server->auth_polls < count ? server->auth_polls : count - 1];
    ++server->auth_polls;
    if (answer == 'A') {
        cJSON *json = cJSON_CreateObject();
        cJSON_AddStringToObject(json, "access_token", FAKE_TOKEN);
        cJSON_AddStringToObject(json, "token_type", "Bearer");
        server->revoked = false;
        return respond_json(sink, json);
    }
    return respond_error(sink, 400, answer == 'D' ? "access_denied" : answer == 'E' ? "expired_token" :
                         "authorization_pending");
}

static esp_err_t serve_device(const cJSON *body, const claw_pkg_sink_t *sink)
{
    if (!field(body, "client_name")[0]) {
        return respond_error(sink, 400, "INVALID_REQUEST");
    }
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "device_code", FAKE_TOKEN "device");
    cJSON_AddStringToObject(json, "user_code", FAKE_USER_CODE);
    cJSON_AddStringToObject(json, "verification_uri", FAKE_SERVER_URL "/device/");
    cJSON_AddStringToObject(json, "verification_uri_complete", FAKE_SERVER_URL "/device/?code=" FAKE_USER_CODE);
    cJSON_AddNumberToObject(json, "expires_in", 600);
    cJSON_AddNumberToObject(json, "interval", 1);
    return respond_status(sink, 201, json);
}

static esp_err_t serve_projects(fake_server_t *server, claw_pkg_method_t method, const cJSON *body,
                                const claw_pkg_sink_t *sink)
{
    char id[FAKE_ID_BYTES];
    if (method == CLAW_PKG_METHOD_POST) {
        for (size_t i = 0; i < server->project_count; ++i) {
            if (!strcmp(server->projects[i].kind, field(body, "kind")) &&
                    !strcmp(server->projects[i].slug, field(body, "slug"))) {
                return respond_error(sink, 409, "PROJECT_EXISTS");
            }
        }
        if (server->project_count == FAKE_MAX_PROJECTS) {
            return respond_error(sink, 409, "LIMIT");
        }
        fake_project_t *project = &server->projects[server->project_count];
        strlcpy(project->kind, field(body, "kind"), sizeof(project->kind));
        strlcpy(project->slug, field(body, "slug"), sizeof(project->slug));
        cJSON *json = cJSON_CreateObject();
        snprintf(id, sizeof(id), "proj-%u", (unsigned)server->project_count++);
        cJSON_AddStringToObject(json, "project_id", id);
        return respond_status(sink, 201, json);
    }
    cJSON *json = cJSON_CreateObject();
    cJSON *items = cJSON_AddArrayToObject(json, "items");
    for (size_t i = 0; i < server->project_count; ++i) {
        cJSON *item = cJSON_CreateObject();
        snprintf(id, sizeof(id), "proj-%u", (unsigned)i);
        cJSON_AddStringToObject(item, "project_id", id);
        cJSON_AddStringToObject(item, "kind", server->projects[i].kind);
        cJSON_AddStringToObject(item, "slug", server->projects[i].slug);
        cJSON_AddNullToObject(item, "runtime_id");
        cJSON_AddItemToArray(items, item);
    }
    return respond_json(sink, json);
}

static esp_err_t serve_drafts(fake_server_t *server, const claw_pkg_sink_t *sink)
{
    char id[FAKE_ID_BYTES];
    cJSON *json = cJSON_CreateObject();
    cJSON *items = cJSON_AddArrayToObject(json, "items");
    for (size_t i = 0; i < server->version_count; ++i) {
        cJSON *item = cJSON_CreateObject();
        snprintf(id, sizeof(id), "proj-%u", (unsigned)server->versions[i].project);
        cJSON_AddStringToObject(item, "project_id", id);
        cJSON_AddStringToObject(item, "version", server->versions[i].version);
        cJSON_AddItemToArray(items, item);
    }
    return respond_json(sink, json);
}

static esp_err_t create_upload(fake_server_t *server, const cJSON *body, const claw_pkg_sink_t *sink)
{
    unsigned project = 0;
    if (sscanf(field(body, "project_id"), "proj-%u", &project) != 1 || project >= server->project_count) {
        return respond_error(sink, 404, "NOT_FOUND");
    }
    for (size_t i = 0; i < server->version_count; ++i) {
        if (server->versions[i].project == project && !strcmp(server->versions[i].version, field(body, "version"))) {
            return respond_error(sink, 409, "VERSION_EXISTS");
        }
    }
    if (server->version_count == FAKE_MAX_VERSIONS) {
        return respond_error(sink, 409, "USER_VERSION_LIMIT");
    }
    fake_version_t *version = &server->versions[server->version_count];
    memset(version, 0, sizeof(*version));
    version->project = project;
    strlcpy(version->version, field(body, "version"), sizeof(version->version));
    strlcpy(version->notes, field(body, "notes"), sizeof(version->notes));
    char id[FAKE_ID_BYTES];
    cJSON *json = cJSON_CreateObject();
    snprintf(id, sizeof(id), "up-%u", (unsigned)server->version_count);
    cJSON_AddStringToObject(json, "upload_id", id);
    snprintf(id, sizeof(id), "ver-%u", (unsigned)server->version_count);
    cJSON_AddStringToObject(json, "version_id", id);
    snprintf(id, sizeof(id), "/api/v1/uploads/up-%u", (unsigned)server->version_count++);
    cJSON_AddStringToObject(json, "upload_url", id);
    return respond_status(sink, 201, json);
}

static fake_version_t *find_version(fake_server_t *server, const char *text, const char *format)
{
    unsigned index = 0;
    return sscanf(text, format, &index) == 1 && index < server->version_count ? &server->versions[index] : NULL;
}

static esp_err_t put_upload(fake_server_t *server, fake_version_t *version, uint8_t *data, size_t size,
                            const claw_pkg_sink_t *sink)
{
    ++server->upload_requests;
    if (server->upload_busy) {
        --server->upload_busy;
        free(data);
        return respond_error(sink, 503, "UPLOAD_BUSY");
    }
    free(server->uploaded);
    server->uploaded = data;
    server->uploaded_size = size;
    version->uploaded = true;
    if (server->lose_upload_response) {
        server->lose_upload_response = false;
        return ESP_FAIL;
    }
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "status", "draft");
    return respond_json(sink, json);
}

// Takes ownership of data, the raw request body.
static esp_err_t serve_author(fake_server_t *server, const claw_pkg_request_t *request, const char *path,
                              const cJSON *body, uint8_t *data, size_t size, const claw_pkg_sink_t *sink)
{
    const claw_pkg_method_t method = request->method;
    esp_err_t err = ESP_OK;
    fake_version_t *version = NULL;
    if (method == CLAW_PKG_METHOD_GET && !strcmp(path, "/me")) {
        cJSON *json = cJSON_CreateObject();
        cJSON_AddStringToObject(cJSON_AddObjectToObject(json, "user"), "handle", FAKE_ACCOUNT);
        err = respond_json(sink, json);
    } else if (method == CLAW_PKG_METHOD_POST && !strcmp(path, "/auth/revoke")) {
        server->revoked = true;
        err = respond_json(sink, cJSON_CreateObject());
    } else if (!strcmp(path, "/me/projects") || (method == CLAW_PKG_METHOD_POST && !strcmp(path, "/projects"))) {
        err = serve_projects(server, method, body, sink);
    } else if (method == CLAW_PKG_METHOD_GET && !strcmp(path, "/drafts")) {
        err = serve_drafts(server, sink);
    } else if (method == CLAW_PKG_METHOD_POST && !strcmp(path, "/uploads")) {
        err = create_upload(server, body, sink);
    } else if ((version = find_version(server, path, "/uploads/up-%u")) && method == CLAW_PKG_METHOD_GET) {
        cJSON *json = cJSON_CreateObject();
        cJSON_AddStringToObject(json, "status", version->uploaded ? "draft" : "processing");
        err = respond_json(sink, json);
    } else if (version && method == CLAW_PKG_METHOD_PUT) {
        err = put_upload(server, version, data, size, sink);
        data = NULL;
    } else if ((version = find_version(server, path, "/versions/ver-%u/action")) && body &&
               !strcmp(field(body, "action"), "submit")) {
        version->submitted = !server->review_limit;
        err = server->review_limit ? respond_error(sink, 409, "PROJECT_REVIEW_LIMIT") :
              respond_json(sink, cJSON_CreateObject());
    } else {
        err = respond_error(sink, 404, "NOT_FOUND");
    }
    free(data);
    return err;
}

static esp_err_t fake_perform(void *ctx, const claw_pkg_request_t *request, const claw_pkg_sink_t *sink)
{
    fake_server_t *server = ctx;
    static const char api[] = FAKE_SERVER_URL "/api/v1";
    if (request->method == CLAW_PKG_METHOD_GET && !request->authorization) {
        return fake_get(server, request->url, request->offset, sink);
    }
    if (strncmp(request->url, api, strlen(api))) {
        return respond_error(sink, 404, "NOT_FOUND");
    }
    const char *path = request->url + strlen(api);
    uint8_t *data = NULL;
    size_t size = 0;
    esp_err_t err = read_body(request, &data, &size);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *body = data ? cJSON_ParseWithLength((const char *)data, size) : NULL;
    if (!request->authorization && !strcmp(path, "/auth/device")) {
        err = serve_device(body, sink);
    } else if (!request->authorization && !strcmp(path, "/auth/token")) {
        err = serve_token(server, body, sink);
    } else if (!request->authorization || strcmp(request->authorization, "Bearer " FAKE_TOKEN) || server->revoked) {
        err = respond_error(sink, 401, "UNAUTHORIZED");
    } else {
        err = serve_author(server, request, path, body, data, size, sink);
        data = NULL;
    }
    cJSON_Delete(body);
    free(data);
    return err;
}

claw_pkg_transport_t fake_server_transport(fake_server_t *server)
{
    return (claw_pkg_transport_t) {
        .perform = fake_perform, .ctx = server
    };
}

/* --- Installer --- */

esp_err_t fake_dir_revision(const char *directory, char out[CLAW_PKG_REVISION_SIZE])
{
    const claw_bundle_packer_config_t config = {.directory = directory, .limits = s_limits};
    claw_bundle_packer_handle_t packer = NULL;
    esp_err_t err = claw_bundle_packer_create(&config, &packer);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t buffer[512];
    uint32_t crc = 0;
    size_t length = 0;
    while ((err = claw_bundle_packer_read(packer, buffer, sizeof(buffer), &length)) == ESP_OK && length) {
        crc = esp_rom_crc32_le(crc, buffer, length);
    }
    claw_bundle_packer_delete(packer);
    snprintf(out, CLAW_PKG_REVISION_SIZE, "%08x", (unsigned)crc);
    return err;
}

static void store_path(const fake_store_t *store, const char *id, char *out)
{
    snprintf(out, FAKE_PATH_BYTES, "%s/%s", store->root, id);
}

static claw_pkg_presence_t store_presence(void *ctx, const char *id)
{
    char path[FAKE_PATH_BYTES];
    struct stat st;
    store_path(ctx, id, path);
    if (!strcmp(id, FAKE_BUILTIN_ID)) {
        return CLAW_PKG_BUILTIN;
    }
    return !stat(path, &st) && S_ISDIR(st.st_mode) ? CLAW_PKG_PRESENT : CLAW_PKG_ABSENT;
}

static esp_err_t store_installed_revision(void *ctx, const char *id, char out[CLAW_PKG_REVISION_SIZE])
{
    char path[FAKE_PATH_BYTES];
    store_path(ctx, id, path);
    return store_presence(ctx, id) == CLAW_PKG_PRESENT ? fake_dir_revision(path, out) : ESP_ERR_NOT_FOUND;
}

static esp_err_t store_staged_revision(void *ctx, const char *directory, char out[CLAW_PKG_REVISION_SIZE])
{
    (void)ctx;
    return fake_dir_revision(directory, out);
}

static esp_err_t store_commit(void *ctx, const char *id, const char *directory, const char *expected)
{
    fake_store_t *store = ctx;
    char target[FAKE_PATH_BYTES], current[CLAW_PKG_REVISION_SIZE];
    store_path(store, id, target);
    if (store->busy) {
        return ESP_ERR_NOT_FINISHED;
    }
    bool present = store_installed_revision(store, id, current) == ESP_OK;
    if (present != (expected != NULL) || (expected && strcmp(current, expected))) {
        return ESP_ERR_INVALID_STATE;
    }
    if (claw_utils_file_remove_tree(target, FAKE_TREE_DEPTH) != ESP_OK ||
            claw_utils_file_make_parent_dirs(target) != ESP_OK) {
        return ESP_FAIL;
    }
    return rename(directory, target) ? ESP_FAIL : ESP_OK;
}

static esp_err_t store_remove(void *ctx, const char *id)
{
    fake_store_t *store = ctx;
    char path[FAKE_PATH_BYTES];
    store_path(store, id, path);
    return store->busy ? ESP_ERR_NOT_FINISHED : claw_utils_file_remove_tree(path, FAKE_TREE_DEPTH);
}

static esp_err_t store_recover(void *ctx, const char *id)
{
    fake_store_t *store = ctx;
    store->recovers++;
    if (store->fail_recover) {
        return ESP_FAIL;
    }
    char target[FAKE_PATH_BYTES], backup[FAKE_PATH_BYTES];
    store_path(store, id, target);
    snprintf(backup, sizeof(backup), "%s/.%s.previous", store->root, id);
    struct stat st;
    if (stat(backup, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return ESP_OK;
    }
    if (store_presence(ctx, id) == CLAW_PKG_PRESENT) {
        return claw_utils_file_remove_tree(backup, FAKE_TREE_DEPTH);
    }
    return rename(backup, target) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t store_list(void *ctx, claw_pkg_visit_t visit, void *arg)
{
    DIR *dir = opendir(((fake_store_t *)ctx)->root);
    if (!dir) {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;
    }
    for (struct dirent * item; (item = readdir(dir));) {
        if (claw_pkg_id_is_valid(item->d_name) && store_presence(ctx, item->d_name) == CLAW_PKG_PRESENT) {
            visit(arg, item->d_name);
        }
    }
    closedir(dir);
    return ESP_OK;
}

static esp_err_t store_directory(void *ctx, const char *id, char *out, size_t size)
{
    return (size_t)snprintf(out, size, "%s/%s", ((fake_store_t *)ctx)->root, id) < size ? ESP_OK :
           ESP_ERR_INVALID_SIZE;
}

claw_pkg_installer_t fake_store_installer(fake_store_t *store)
{
    return (claw_pkg_installer_t) {
        .limits = s_limits,
        .presence = store_presence,
        .installed_revision = store_installed_revision,
        .staged_revision = store_staged_revision,
        .commit = store_commit,
        .remove = store_remove,
        .recover = store_recover,
        .list = store_list,
        .directory = store_directory,
        .ctx = store,
    };
}
