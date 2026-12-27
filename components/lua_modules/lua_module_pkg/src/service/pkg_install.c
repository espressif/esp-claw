/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_utils_file.h"
#include "esp_log.h"

#define PKG_SPACE_MARGIN       (64 * 1024)
#define PKG_DOWNLOAD_FAILURES  4
#define PKG_TEXT_FIELD_SIZE    64
#define PKG_HTTP_OK            200
#define PKG_HTTP_PARTIAL       206

static const char *TAG = "claw_pkg";

typedef struct {
    char version_id[PKG_TEXT_FIELD_SIZE];
    char version[PKG_TEXT_FIELD_SIZE];
    char project_id[PKG_TEXT_FIELD_SIZE];
    char sha256[CLAW_BUNDLE_SHA256_HEX_LEN + 1];
    char url[PKG_URL_SIZE];
    uint64_t size;
} release_t;

typedef struct {
    claw_pkg_handle_t pkg;
    pkg_job_t *job;
    claw_bundle_extractor_handle_t extractor;
    uint64_t size;
    uint64_t skip;     // Leading bytes to drop when the server ignored the Range request
    uint64_t reported; // Progress last published to listeners
    int status;
    esp_err_t extract_err;
} download_t;

uint64_t pkg_max_bundle_bytes(const claw_pkg_installer_t *installer)
{
    return CLAW_BUNDLE_PREFIX_BYTES + (uint64_t)installer->limits.max_table_bytes + installer->limits.max_total_bytes;
}

static bool copy_field(const cJSON *object, const char *key, char *out, size_t size)
{
    const char *value = pkg_json_string(object, key);
    return value && value[0] && strlcpy(out, value, size) < size;
}

static bool resolve(claw_pkg_handle_t pkg, pkg_job_t *job, release_t *release, pkg_outcome_t *outcome)
{
    char url[PKG_URL_SIZE];
    if (pkg_package_url(pkg, job->info.kind, job->info.package, url, sizeof(url)) != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "server URL too long");
        return false;
    }
    char *body = NULL;
    size_t length = 0;
    int status = 0;
    esp_err_t err = pkg_fetch(pkg, job, url, PKG_API_MAX_BYTES, &body, &length, &status);
    if (!body) {
        pkg_fail_transfer(outcome, err, status);
        return false;
    }
    cJSON *root = cJSON_ParseWithLength(body, length);
    free(body);
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(root, "bundle_size");
    const char *runtime_id = pkg_json_string(root, "runtime_id");
    bool ok = runtime_id && !strcmp(runtime_id, job->info.package) && cJSON_IsNumber(size) && size->valuedouble > 0 &&
              copy_field(root, PKG_KEY_VERSION_ID, release->version_id, sizeof(release->version_id)) &&
              copy_field(root, PKG_KEY_VERSION, release->version, sizeof(release->version)) &&
              copy_field(root, PKG_KEY_PROJECT_ID, release->project_id, sizeof(release->project_id)) &&
              copy_field(root, PKG_KEY_SHA256, release->sha256, sizeof(release->sha256)) &&
              pkg_is_sha256_hex(release->sha256) && copy_field(root, "bundle_url", release->url, sizeof(release->url)) &&
              !strncmp(release->url, "https://", strlen("https://"));
    release->size = ok ? (uint64_t)size->valuedouble : 0;
    cJSON_Delete(root);
    if (!ok) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "malformed package record");
    }
    return ok;
}

static void fail_extract(pkg_outcome_t *outcome, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_SIZE:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_TOO_LARGE, "bundle exceeds device limits or is truncated");
        break;
    case ESP_ERR_NOT_SUPPORTED:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "unsupported bundle version or file name");
        break;
    case ESP_ERR_INVALID_CRC:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BAD_BUNDLE, "checksum mismatch");
        break;
    case ESP_ERR_NO_MEM:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        break;
    case ESP_FAIL:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "write failed");
        break;
    default:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BAD_BUNDLE, "malformed bundle: %s", esp_err_to_name(err));
        break;
    }
}

static void fail_installer(pkg_outcome_t *outcome, esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_FINISHED:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BUSY, "package is in use");
        break;
    case ESP_ERR_INVALID_STATE:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_LOCAL, "package changed on the device");
        break;
    case ESP_ERR_INVALID_ARG:
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_INVALID_SIZE:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "device rejected the package: %s", esp_err_to_name(err));
        break;
    case ESP_ERR_NO_MEM:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        break;
    default:
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "%s", esp_err_to_name(err));
        break;
    }
}

/* --- Download --- */

static esp_err_t download_begin(void *ctx, int status, int64_t content_length)
{
    (void)content_length;
    download_t *download = ctx;
    download->status = status;
    uint64_t received = claw_bundle_extractor_received(download->extractor);
    download->skip = status == PKG_HTTP_OK ? received : 0;
    return ESP_OK;
}

static esp_err_t download_data(void *ctx, const void *data, size_t length)
{
    download_t *download = ctx;
    if (pkg_should_stop(download->pkg, download->job)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (download->status != PKG_HTTP_OK && download->status != PKG_HTTP_PARTIAL) {
        return ESP_OK;
    }
    const uint8_t *bytes = data;
    size_t skipped = download->skip < length ? (size_t)download->skip : length;
    download->skip -= skipped;
    esp_err_t err = claw_bundle_extractor_write(download->extractor, bytes + skipped, length - skipped);
    if (err != ESP_OK) {
        download->extract_err = err;
        return err;
    }
    uint64_t received = claw_bundle_extractor_received(download->extractor);
    if (received - download->reported >= PKG_PROGRESS_STEP || received == download->size) {
        download->reported = received;
        pkg_job_progress(download->pkg, download->job, "download", received, download->size);
    }
    return ESP_OK;
}

static bool download(claw_pkg_handle_t pkg, pkg_job_t *job, const release_t *release, download_t *state,
                     pkg_outcome_t *outcome)
{
    const claw_pkg_sink_t sink = {.begin = download_begin, .data = download_data, .ctx = state};
    esp_err_t err = ESP_FAIL;
    bool success_status = false;
    unsigned failures = 0;
    pkg_job_progress(pkg, job, "download", 0, release->size);
    while (failures < PKG_DOWNLOAD_FAILURES && claw_bundle_extractor_received(state->extractor) < release->size) {
        if (failures && !pkg_backoff(pkg, job, failures - 1)) {
            break;
        }
        const uint64_t offset = claw_bundle_extractor_received(state->extractor);
        state->status = 0;
        const claw_pkg_request_t request = {.method = CLAW_PKG_METHOD_GET, .url = release->url, .offset = offset};
        err = pkg->transport.perform(pkg->transport.ctx, &request, &sink);
        if (state->extract_err || pkg_should_stop(pkg, job)) {
            break;
        }
        success_status = state->status == PKG_HTTP_OK || state->status == PKG_HTTP_PARTIAL;
        if (err == ESP_OK && !success_status && !pkg_status_retryable(state->status)) {
            break;
        }
        // A dropped connection that delivered data resumes without spending a retry.
        failures = claw_bundle_extractor_received(state->extractor) > offset ? 0 : failures + 1;
    }
    if (state->extract_err) {
        fail_extract(outcome, state->extract_err);
    } else if (claw_bundle_extractor_received(state->extractor) < release->size && err == ESP_OK && success_status) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NETWORK, "download incomplete");
    } else if (claw_bundle_extractor_received(state->extractor) < release->size) {
        pkg_fail_transfer(outcome, err, state->status);
    } else {
        err = claw_bundle_extractor_finish(state->extractor);
        if (err != ESP_OK) {
            fail_extract(outcome, err);
        }
    }
    return !outcome->code;
}

/* --- Install --- */

static cJSON *build_journal(const pkg_job_t *job, const release_t *release, const char *revision)
{
    cJSON *journal = cJSON_CreateObject();
    cJSON *receipt = journal ? cJSON_AddObjectToObject(journal, PKG_KEY_RECEIPT) : NULL;
    bool ok = receipt && cJSON_AddStringToObject(journal, PKG_KEY_KIND, claw_pkg_kind_name(job->info.kind)) &&
              cJSON_AddStringToObject(journal, PKG_KEY_ID, job->info.package) &&
              cJSON_AddStringToObject(journal, PKG_KEY_REVISION, revision) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_VERSION_ID, release->version_id) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_VERSION, release->version) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_PROJECT_ID, release->project_id) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_REVISION, revision) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_SHA256, release->sha256) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_LATEST_ID, release->version_id) &&
              cJSON_AddStringToObject(receipt, PKG_KEY_LATEST, release->version);
    if (!ok) {
        cJSON_Delete(journal);
        return NULL;
    }
    return journal;
}

// Decides whether the installed copy may be replaced; *expected receives its revision when present.
static bool check_local(claw_pkg_handle_t pkg, pkg_job_t *job, const release_t *release, char *expected,
                        bool *present, pkg_outcome_t *outcome)
{
    const claw_pkg_installer_t *installer = &pkg->installers[job->info.kind];
    claw_pkg_presence_t presence = installer->presence(installer->ctx, job->info.package);
    *present = presence == CLAW_PKG_PRESENT;
    if (presence == CLAW_PKG_BUILTIN) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BUILTIN, "firmware package cannot be replaced");
        return false;
    }
    if (!*present) {
        return true;
    }
    esp_err_t err = installer->installed_revision(installer->ctx, job->info.package, expected);
    if (err != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_LOCAL, "installed package is unreadable: %s", esp_err_to_name(err));
        return false;
    }
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    const cJSON *receipt = pkg_receipt_get(pkg, job->info.kind, job->info.package);
    const char *revision = pkg_json_string(receipt, PKG_KEY_REVISION);
    const char *version_id = pkg_json_string(receipt, PKG_KEY_VERSION_ID);
    bool pristine = revision && !strcmp(revision, expected);
    bool current = pristine && version_id && !strcmp(version_id, release->version_id);
    xSemaphoreGive(pkg->lock);
    if (current) {
        outcome->result = "up_to_date";
        return false;
    }
    if (!pristine && !job->replace) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_LOCAL, "installed copy was modified or not installed from the store");
        return false;
    }
    return true;
}

static bool check_space(claw_pkg_handle_t pkg, const claw_pkg_installer_t *installer, uint64_t size,
                        pkg_outcome_t *outcome)
{
    if (size > pkg_max_bundle_bytes(installer)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_TOO_LARGE, "%" PRIu64 " bytes exceeds the device limit", size);
        return false;
    }
    uint64_t free_bytes = 0;
    if (pkg->free_space && pkg->free_space(pkg->free_space_ctx, &free_bytes) == ESP_OK &&
            free_bytes < size + PKG_SPACE_MARGIN) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_SPACE, "%" PRIu64 " bytes free", free_bytes);
        return false;
    }
    return true;
}

static void commit(claw_pkg_handle_t pkg, pkg_job_t *job, const release_t *release, const char *stage,
                   const char *expected, pkg_outcome_t *outcome)
{
    const claw_pkg_installer_t *installer = &pkg->installers[job->info.kind];
    char revision[CLAW_PKG_REVISION_SIZE] = {0};
    pkg_job_progress(pkg, job, "verify", release->size, release->size);
    esp_err_t err = installer->staged_revision(installer->ctx, stage, revision);
    if (err != ESP_OK) {
        fail_installer(outcome, err);
        return;
    }
    cJSON *journal = build_journal(job, release, revision);
    if (!journal) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        return;
    }
    pkg_job_progress(pkg, job, "commit", release->size, release->size);
    err = pkg_journal_write(pkg, journal);
    if (err == ESP_OK) {
        err = installer->commit(installer->ctx, job->info.package, stage, expected);
        if (err != ESP_OK) {
            (void)pkg_journal_clear(pkg);
            fail_installer(outcome, err);
        }
    } else {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "write journal: %s", esp_err_to_name(err));
    }
    if (!outcome->code) {
        xSemaphoreTake(pkg->lock, portMAX_DELAY);
        cJSON *receipt = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(journal, PKG_KEY_RECEIPT), true);
        err = receipt ? pkg_receipt_put(pkg, job->info.kind, job->info.package, receipt) : ESP_ERR_NO_MEM;
        if (err == ESP_OK) {
            err = pkg_receipts_save(pkg);
        }
        xSemaphoreGive(pkg->lock);
        // On failure the journal stays so the next boot records the receipt.
        if (err == ESP_OK) {
            (void)pkg_journal_clear(pkg);
        }
        outcome->result = expected ? "updated" : "installed";
    }
    cJSON_Delete(journal);
}

void pkg_run_install(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    const claw_pkg_installer_t *installer = &pkg->installers[job->info.kind];
    release_t *release = calloc(1, sizeof(*release));
    if (!release) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        return;
    }
    char expected[CLAW_PKG_REVISION_SIZE] = {0}, stage[PKG_PATH_SIZE], marker[PKG_PATH_SIZE];
    bool present = false;
    pkg_job_progress(pkg, job, "resolve", 0, 0);
    if (!resolve(pkg, job, release, outcome) || !check_local(pkg, job, release, expected, &present, outcome) ||
            !check_space(pkg, installer, release->size, outcome)) {
        free(release);
        return;
    }
    char name[16];
    snprintf(name, sizeof(name), "%u", (unsigned)job->info.id);
    esp_err_t err = pkg_store_path(pkg, true, PKG_STAGING_DIR, name, stage, sizeof(stage));
    if (err == ESP_OK && snprintf(marker, sizeof(marker), "%s/x", stage) >= (int)sizeof(marker)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        err = claw_utils_file_remove_tree(stage, PKG_TREE_DEPTH);
    }
    if (err == ESP_OK) {
        err = claw_utils_file_make_parent_dirs(marker); // Creates the stage itself for empty bundles.
    }
    download_t state = {.pkg = pkg, .job = job, .size = release->size};
    if (err == ESP_OK) {
        const claw_bundle_extractor_config_t config = {
            .directory = stage,
            .limits = installer->limits,
            .path_filter = installer->path_filter,
            .filter_ctx = installer->ctx,
            .expected_size = release->size,
            .expected_sha256 = release->sha256,
        };
        err = claw_bundle_extractor_create(&config, &state.extractor);
    }
    if (err != ESP_OK) {
        pkg_outcome_fail(outcome, err == ESP_ERR_NO_MEM ? CLAW_PKG_ERR_NO_MEMORY : CLAW_PKG_ERR_STORAGE,
                         "prepare staging: %s", esp_err_to_name(err));
    } else if (download(pkg, job, release, &state, outcome) && !pkg_should_stop(pkg, job)) {
        commit(pkg, job, release, stage, present ? expected : NULL, outcome);
    }
    claw_bundle_extractor_delete(state.extractor);
    state.extractor = NULL;
    if (claw_utils_file_remove_tree(stage, PKG_TREE_DEPTH) != ESP_OK) {
        ESP_LOGW(TAG, "Staging cleanup failed: %s", stage);
    }
    free(release);
}

/* --- Remove --- */

void pkg_run_remove(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    const claw_pkg_installer_t *installer = &pkg->installers[job->info.kind];
    const char *id = job->info.package;
    claw_pkg_presence_t presence = installer->presence(installer->ctx, id);
    esp_err_t err = ESP_OK;
    if (presence == CLAW_PKG_BUILTIN) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_BUILTIN, "firmware package cannot be removed");
        return;
    }
    if (presence == CLAW_PKG_PRESENT) {
        pkg_job_progress(pkg, job, "remove", 0, 0);
        err = installer->remove(installer->ctx, id);
    }
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        fail_installer(outcome, err);
        return;
    }
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    esp_err_t saved = pkg_receipt_drop(pkg, job->info.kind, id) ? pkg_receipts_save(pkg) : ESP_OK;
    xSemaphoreGive(pkg->lock);
    if (presence != CLAW_PKG_PRESENT || err == ESP_ERR_NOT_FOUND) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NOT_INSTALLED, "%s is not installed", id);
    } else if (saved != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "save receipts: %s", esp_err_to_name(saved));
    } else {
        outcome->result = "removed";
    }
}
