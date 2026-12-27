/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PKG_UPLOAD_ATTEMPTS   3
#define PKG_SERVER_ID_SIZE    64
#define PKG_HTTP_CONFLICT     409
#define PKG_HTTP_UNAVAILABLE  503
#define PKG_FIRST_VERSION     "1.0.0"

#define PKG_SERVER_PROJECT_EXISTS "PROJECT_EXISTS"
#define PKG_SERVER_REVIEW_LIMIT   "PROJECT_REVIEW_LIMIT"
#define PKG_SERVER_UPLOAD_BUSY    "UPLOAD_BUSY"
#define PKG_UPLOAD_STATUS_DRAFT   "draft"

#define PKG_RESULT_SUBMITTED "submitted"
#define PKG_RESULT_UPLOADED  "uploaded"

typedef struct {
    claw_pkg_handle_t pkg;
    pkg_job_t *job;
    const char *token;
    claw_bundle_packer_config_t packer;
    char directory[PKG_PATH_SIZE];
    char slug[CLAW_PKG_ID_MAX_LEN + 1];
    char project_id[PKG_SERVER_ID_SIZE];
    char version_id[PKG_SERVER_ID_SIZE];
    char upload_id[PKG_SERVER_ID_SIZE];
    char upload_path[PKG_URL_SIZE];
} publish_t;

typedef struct {
    publish_t *publish;
    claw_bundle_packer_handle_t packer;
    uint64_t sent;
    uint64_t reported;
    uint64_t total;
    esp_err_t read_err;
} upload_body_t;

static const char *json_text(const cJSON *json, const char *key)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, key));
    return text ? text : "";
}

static bool copy_text(const cJSON *json, const char *key, char *out, size_t size)
{
    const char *text = json_text(json, key);
    return text[0] && strlcpy(out, text, size) < size;
}

static esp_err_t call(publish_t *publish, claw_pkg_method_t method, const char *path, const cJSON *json,
                      const claw_pkg_body_t *body, pkg_api_result_t *result)
{
    const pkg_api_request_t request = {
        .method = method, .path = path, .json = json, .body = body, .token = publish->token,
    };
    return pkg_api_call(publish->pkg, publish->job, &request, result);
}

bool pkg_version_is_valid(const char *version)
{
    // MAJOR.MINOR.PATCH with an optional pre-release; the store rejects a "v" prefix and build metadata.
    if (!version || strnlen(version, CLAW_PKG_VERSION_SIZE) >= CLAW_PKG_VERSION_SIZE) {
        return false;
    }
    const char *c = version;
    for (int part = 0; part < 3; ++part) {
        if (!isdigit((unsigned char) * c) || (*c == '0' && isdigit((unsigned char)c[1]))) {
            return false;
        }
        while (isdigit((unsigned char) * c)) {
            ++c;
        }
        if (part < 2 && *c++ != '.') {
            return false;
        }
    }
    if (*c == '-') {
        if (!*++c) {
            return false;
        }
        for (; *c; ++c) {
            if (!isalnum((unsigned char) * c) && *c != '.' && *c != '-') {
                return false;
            }
        }
    }
    return *c == '\0';
}

/* --- Package --- */

static void fail_pack(pkg_outcome_t *outcome, esp_err_t err)
{
    if (err == ESP_ERR_INVALID_SIZE) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_TOO_LARGE, "package exceeds the store limits");
    } else if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_SUPPORTED) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "package has files the store does not accept");
    } else if (err == ESP_ERR_NOT_FOUND) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NOT_INSTALLED, "package has no files");
    } else if (err == ESP_ERR_NO_MEM) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
    } else {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "%s", esp_err_to_name(err));
    }
}

// Store slugs are lowercase package ids that start with a letter or digit.
static bool make_slug(const char *id, char *out, size_t size)
{
    size_t length = strlcpy(out, id, size);
    for (char *c = out; *c; ++c) {
        *c = (char)tolower((unsigned char) * c);
    }
    return length < size && isalnum((unsigned char)out[0]);
}

static bool open_package(publish_t *publish, claw_bundle_packer_handle_t *packer, pkg_outcome_t *outcome)
{
    claw_pkg_handle_t pkg = publish->pkg;
    const claw_pkg_kind_t kind = publish->job->info.kind;
    const char *id = publish->job->info.package;
    const claw_pkg_installer_t *installer = &pkg->installers[kind];
    pkg_job_progress(pkg, publish->job, "pack", 0, 0);
    claw_pkg_presence_t presence = installer->presence(installer->ctx, id);
    if (presence == CLAW_PKG_BUILTIN) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BUILTIN, "firmware package");
        return false;
    }
    if (presence != CLAW_PKG_PRESENT) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NOT_INSTALLED, "not installed");
        return false;
    }
    if (!make_slug(id, publish->slug, sizeof(publish->slug))) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "package id must start with a letter or digit");
        return false;
    }
    esp_err_t err = installer->directory(installer->ctx, id, publish->directory, sizeof(publish->directory));
    if (err != ESP_OK) {
        fail_pack(outcome, err);
        return false;
    }
    publish->packer = (claw_bundle_packer_config_t) {
        .directory = publish->directory,
        .limits = installer->limits,
        .path_filter = installer->path_filter,
        .filter_ctx = installer->ctx,
    };
    err = claw_bundle_packer_create(&publish->packer, packer);
    if (err != ESP_OK) {
        fail_pack(outcome, err);
        return false;
    }
    return true;
}

/* --- Project and version --- */

static bool find_project(publish_t *publish, const cJSON *items)
{
    const char *kind = claw_pkg_kind_name(publish->job->info.kind);
    const cJSON *by_slug = NULL;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        const char *runtime_id = json_text(item, "runtime_id");
        if (strcmp(json_text(item, "kind"), kind)) {
            continue;
        }
        if (runtime_id[0] && !strcasecmp(runtime_id, publish->job->info.package)) {
            by_slug = item; // A bound runtime id is authoritative.
            break;
        }
        if (!by_slug && !runtime_id[0] && !strcmp(json_text(item, "slug"), publish->slug)) {
            by_slug = item;
        }
    }
    return by_slug && copy_text(by_slug, "project_id", publish->project_id, sizeof(publish->project_id));
}

static bool resolve_project(publish_t *publish, pkg_outcome_t *outcome)
{
    pkg_job_progress(publish->pkg, publish->job, "prepare", 0, 0);
    for (int attempt = 0; attempt < 2; ++attempt) {
        pkg_api_result_t result;
        esp_err_t err = call(publish, CLAW_PKG_METHOD_GET, "/api/v1/me/projects", NULL, NULL, &result);
        if (err != ESP_OK || !pkg_api_ok(&result)) {
            pkg_api_fail(publish->pkg, outcome, err, &result);
            pkg_api_result_free(&result);
            return false;
        }
        bool found = find_project(publish, cJSON_GetObjectItemCaseSensitive(result.json, "items"));
        pkg_api_result_free(&result);
        if (found) {
            return true;
        }
        if (attempt) {
            break;
        }
        cJSON *body = cJSON_CreateObject();
        bool built = body && cJSON_AddStringToObject(body, "kind", claw_pkg_kind_name(publish->job->info.kind)) &&
                     cJSON_AddStringToObject(body, "slug", publish->slug);
        result = (pkg_api_result_t) {
            .error = ""
        };
        err = built ? call(publish, CLAW_PKG_METHOD_POST, "/api/v1/projects", body, NULL, &result) : ESP_ERR_NO_MEM;
        cJSON_Delete(body);
        body = NULL;
        found = err == ESP_OK && pkg_api_ok(&result) &&
                copy_text(result.json, "project_id", publish->project_id, sizeof(publish->project_id));
        bool exists = err == ESP_OK && result.status == PKG_HTTP_CONFLICT &&
                      !strcmp(result.error, PKG_SERVER_PROJECT_EXISTS);
        if (!found && !exists) {
            pkg_api_fail(publish->pkg, outcome, err == ESP_OK && pkg_api_ok(&result) ? ESP_ERR_INVALID_RESPONSE : err,
                         &result);
        }
        pkg_api_result_free(&result);
        if (found || !exists) {
            return found;
        }
    }
    pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "store project name is used by another package");
    return false;
}

static bool parse_core(const char *version, unsigned out[3])
{
    char tail = '\0';
    int parsed = sscanf(version, "%u.%u.%u%c", &out[0], &out[1], &out[2], &tail);
    return parsed == 3 || (parsed == 4 && tail == '-');
}

static int compare_core(const unsigned a[3], const unsigned b[3])
{
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) {
            return a[i] > b[i] ? 1 : -1;
        }
    }
    return 0;
}

static void set_version(publish_t *publish, const char *version)
{
    xSemaphoreTake(publish->pkg->lock, portMAX_DELAY);
    strlcpy(publish->job->info.version, version, sizeof(publish->job->info.version));
    xSemaphoreGive(publish->pkg->lock);
}

// Without an explicit version, the next patch after every version of the project, drafts included.
static bool pick_version(publish_t *publish, pkg_outcome_t *outcome)
{
    if (publish->job->info.version[0]) {
        return true;
    }
    pkg_api_result_t result;
    esp_err_t err = call(publish, CLAW_PKG_METHOD_GET, "/api/v1/drafts", NULL, NULL, &result);
    if (err != ESP_OK || !pkg_api_ok(&result)) {
        pkg_api_fail(publish->pkg, outcome, err, &result);
        pkg_api_result_free(&result);
        return false;
    }
    unsigned best[3] = {0};
    bool any = false;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(result.json, "items")) {
        unsigned core[3];
        if (strcmp(json_text(item, "project_id"), publish->project_id) || !parse_core(json_text(item, "version"), core)) {
            continue;
        }
        if (!any || compare_core(core, best) > 0) {
            memcpy(best, core, sizeof(best));
        }
        any = true;
    }
    pkg_api_result_free(&result);
    char version[CLAW_PKG_VERSION_SIZE];
    if (any) {
        snprintf(version, sizeof(version), "%u.%u.%u", best[0], best[1], best[2] + 1);
    } else {
        strlcpy(version, PKG_FIRST_VERSION, sizeof(version));
    }
    set_version(publish, version);
    return true;
}

/* --- Upload --- */

static bool create_upload(publish_t *publish, pkg_outcome_t *outcome)
{
    claw_pkg_handle_t pkg = publish->pkg;
    cJSON *body = cJSON_CreateObject();
    bool built = body && cJSON_AddStringToObject(body, "project_id", publish->project_id) &&
                 cJSON_AddStringToObject(body, "version", publish->job->info.version) &&
                 (!publish->job->notes || cJSON_AddStringToObject(body, "notes", publish->job->notes));
    pkg_api_result_t result = {.error = ""};
    esp_err_t err = built ? call(publish, CLAW_PKG_METHOD_POST, "/api/v1/uploads", body, NULL, &result) :
                    ESP_ERR_NO_MEM;
    cJSON_Delete(body);
    body = NULL;
    char url[PKG_URL_SIZE] = "";
    bool ok = err == ESP_OK && pkg_api_ok(&result) &&
              copy_text(result.json, "upload_id", publish->upload_id, sizeof(publish->upload_id)) &&
              copy_text(result.json, "version_id", publish->version_id, sizeof(publish->version_id)) &&
              copy_text(result.json, "upload_url", url, sizeof(url));
    if (err != ESP_OK || !pkg_api_ok(&result)) {
        pkg_api_fail(pkg, outcome, err, &result);
    }
    pkg_api_result_free(&result);
    if (!ok) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "invalid response");
        return false;
    }
    // The token goes only to the store itself.
    size_t prefix = strlen(pkg->server_url);
    const char *path = !strncmp(url, pkg->server_url, prefix) ? url + prefix : url;
    if (path[0] != '/' || strlcpy(publish->upload_path, path, sizeof(publish->upload_path)) >=
            sizeof(publish->upload_path)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "unexpected upload URL");
        return false;
    }
    return true;
}

static esp_err_t upload_read(void *ctx, void *buffer, size_t capacity, size_t *length)
{
    upload_body_t *upload = ctx;
    publish_t *publish = upload->publish;
    if (pkg_should_stop(publish->pkg, publish->job)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_bundle_packer_read(upload->packer, buffer, capacity, length);
    if (err != ESP_OK) {
        upload->read_err = err;
        return err;
    }
    upload->sent += *length;
    if (upload->sent - upload->reported >= PKG_PROGRESS_STEP || upload->sent == upload->total) {
        upload->reported = upload->sent;
        pkg_job_progress(publish->pkg, publish->job, "upload", upload->sent, upload->total);
    }
    return ESP_OK;
}

// After a lost response the upload session tells whether the bundle arrived.
static bool upload_arrived(publish_t *publish)
{
    char path[PKG_URL_SIZE];
    snprintf(path, sizeof(path), "/api/v1/uploads/%s", publish->upload_id);
    pkg_api_result_t result;
    esp_err_t err = call(publish, CLAW_PKG_METHOD_GET, path, NULL, NULL, &result);
    bool arrived = err == ESP_OK && pkg_api_ok(&result) &&
                   !strcmp(json_text(result.json, "status"), PKG_UPLOAD_STATUS_DRAFT);
    pkg_api_result_free(&result);
    return arrived;
}

static bool upload(publish_t *publish, claw_bundle_packer_handle_t *packer, pkg_outcome_t *outcome)
{
    claw_pkg_handle_t pkg = publish->pkg;
    pkg_job_t *job = publish->job;
    pkg_api_result_t result = {.error = ""};
    esp_err_t err = ESP_FAIL;
    upload_body_t state = {0};
    for (unsigned attempt = 0; attempt < PKG_UPLOAD_ATTEMPTS; ++attempt) {
        if (attempt && !pkg_backoff(pkg, job, attempt)) {
            break;
        }
        if (!*packer) {
            err = claw_bundle_packer_create(&publish->packer, packer);
            if (err != ESP_OK) {
                fail_pack(outcome, err);
                return false;
            }
        }
        state = (upload_body_t) {
            .publish = publish, .packer = *packer, .total = claw_bundle_packer_size(*packer)
        };
        const claw_pkg_body_t body = {.length = state.total, .read = upload_read, .ctx = &state};
        pkg_job_progress(pkg, job, "upload", 0, state.total);
        err = call(publish, CLAW_PKG_METHOD_PUT, publish->upload_path, NULL, &body, &result);
        claw_bundle_packer_delete(*packer);
        *packer = NULL; // A retry streams the bundle again from a fresh scan.
        bool busy = err == ESP_OK && result.status == PKG_HTTP_UNAVAILABLE &&
                    !strcmp(result.error, PKG_SERVER_UPLOAD_BUSY);
        if (!busy) {
            break;
        }
        pkg_api_result_free(&result);
    }
    bool ok = err == ESP_OK && pkg_api_ok(&result);
    if (state.read_err == ESP_ERR_INVALID_STATE) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BUSY, "package changed during upload");
    } else if (state.read_err != ESP_OK) {
        fail_pack(outcome, state.read_err);
    } else if (!ok && err != ESP_OK && err != ESP_ERR_NO_MEM && !pkg_should_stop(pkg, job) &&
               upload_arrived(publish)) {
        ok = true;
    } else if (!ok) {
        pkg_api_fail(pkg, outcome, err, &result);
    }
    pkg_api_result_free(&result);
    return ok && !outcome->code;
}

static bool submit_review(publish_t *publish, pkg_outcome_t *outcome)
{
    pkg_job_progress(publish->pkg, publish->job, "submit", 0, 0);
    char path[PKG_URL_SIZE];
    snprintf(path, sizeof(path), "/api/v1/versions/%s/action", publish->version_id);
    cJSON *body = cJSON_CreateObject();
    pkg_api_result_t result = {.error = ""};
    esp_err_t err = body && cJSON_AddStringToObject(body, "action", "submit") ?
                    call(publish, CLAW_PKG_METHOD_POST, path, body, NULL, &result) : ESP_ERR_NO_MEM;
    cJSON_Delete(body);
    body = NULL;
    if (err == ESP_OK && pkg_api_ok(&result)) {
        outcome->result = PKG_RESULT_SUBMITTED;
    } else if (err == ESP_OK && result.status == PKG_HTTP_CONFLICT && !strcmp(result.error, PKG_SERVER_REVIEW_LIMIT)) {
        outcome->result = PKG_RESULT_UPLOADED; // Another version of the project is already under review.
    } else {
        pkg_api_fail(publish->pkg, outcome, err, &result);
    }
    pkg_api_result_free(&result);
    return !outcome->code;
}

void pkg_run_publish(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    char token[CLAW_PKG_TOKEN_MAX_LEN + 1];
    if (!pkg_token_copy(pkg, token)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_UNAUTHORIZED, "sign in first");
        return;
    }
    // Kept off the worker stack, which also has to hold a TLS handshake.
    publish_t *publish = calloc(1, sizeof(*publish));
    claw_bundle_packer_handle_t packer = NULL;
    if (!publish) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
    } else {
        *publish = (publish_t) {
            .pkg = pkg, .job = job, .token = token
        };
        (void)(open_package(publish, &packer, outcome) && resolve_project(publish, outcome) &&
               pick_version(publish, outcome) && create_upload(publish, outcome) &&
               upload(publish, &packer, outcome) && submit_review(publish, outcome));
    }
    claw_bundle_packer_delete(packer);
    packer = NULL;
    free(publish);
    publish = NULL;
    pkg_wipe(token, sizeof(token));
}
