/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdatomic.h>

#include "claw_pkg.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define PKG_ICON_SLOTS        16
#define PKG_PATH_SIZE         192
#define PKG_URL_SIZE          512
#define PKG_TREE_DEPTH        16
#define PKG_API_MAX_BYTES     (256 * 1024)
#define PKG_ICON_MAX_BYTES    (128 * 1024)
#define PKG_CATALOG_CACHE_MAX 16
#define PKG_ICON_CACHE_MAX    48
#define PKG_HTTP_NOT_FOUND    404
#define PKG_PROGRESS_STEP     (16 * 1024)
#define PKG_CLIENT_NAME_MAX_LEN 80

#define PKG_RECEIPTS_FILE "installed.json"
#define PKG_JOURNAL_FILE  "journal.json"
#define PKG_STAGING_DIR   "staging"
#define PKG_CATALOG_DIR   "catalog"
#define PKG_ICONS_DIR     "icons"

// Receipt and catalog JSON keys shared by the writer and the readers.
#define PKG_KEY_ID             "id"
#define PKG_KEY_VERSION        "version"
#define PKG_KEY_VERSION_ID     "version_id"
#define PKG_KEY_PROJECT_ID     "project_id"
#define PKG_KEY_REVISION       "revision"
#define PKG_KEY_SHA256         "sha256"
#define PKG_KEY_LATEST         "latest_version"
#define PKG_KEY_LATEST_ID      "latest_version_id"
#define PKG_KEY_KIND           "kind"
#define PKG_KEY_RECEIPT        "receipt"

#define PKG_WAIT_FOREVER UINT32_MAX

typedef struct {
    claw_pkg_job_info_t info;
    char *query; // Refresh: URL query string of the catalog request
    char *notes; // Publish: release notes, or NULL
    atomic_bool cancel;
    bool replace;
    bool used;
} pkg_job_t;

typedef enum {
    PKG_ICON_FREE = 0,
    PKG_ICON_QUEUED,
    PKG_ICON_RUNNING,
    PKG_ICON_FAILED,
} pkg_icon_state_t;

typedef struct {
    pkg_icon_state_t state;
    uint32_t key;
    char *url;
} pkg_icon_t;

typedef struct pkg_listener {
    claw_pkg_listener_t callback;
    void *ctx;
    struct pkg_listener *next;
} pkg_listener_t;

// Sign-in waiting for approval. Only the worker touches it; device_code is secret and never logged.
typedef struct {
    pkg_job_t *job; // Parked login job, NULL when no sign-in waits
    char device_code[CLAW_PKG_TOKEN_MAX_LEN + 1];
    int64_t next_poll_us;
    int64_t deadline_us;
    uint32_t interval_ms;
} pkg_login_t;

// Result of one worker action, applied to the job under the lock.
typedef struct {
    const char *result;
    const char *code;
    char message[CLAW_PKG_ERROR_MESSAGE_SIZE];
} pkg_outcome_t;

struct claw_pkg_t {
    char *server_url;
    char *data_dir;
    char *cache_dir;
    claw_pkg_transport_t transport;
    claw_pkg_installer_t installers[CLAW_PKG_KIND_MAX];
    esp_err_t (*free_space)(void *ctx, uint64_t *free_bytes);
    void *free_space_ctx;
    claw_service_ref_handle_t ref;
    SemaphoreHandle_t lock;          // Guards jobs, icons and receipts
    SemaphoreHandle_t listener_lock; // Serializes listener calls against removal
    SemaphoreHandle_t wake;
    SemaphoreHandle_t exited;
    pkg_job_t jobs[CLAW_PKG_MAX_JOBS];
    uint32_t next_job;
    pkg_icon_t icons[PKG_ICON_SLOTS];
    pkg_listener_t *listeners;
    cJSON *receipts; // {"app": {id: receipt}, "skill": {...}}
    char *client_name;
    char *token;     // Secret access token, NULL when signed out; guarded by lock
    claw_pkg_account_t account; // token is not part of it; guarded by lock
    uint32_t credential_revision; // Distinguishes credential replacements under lock
    claw_pkg_save_credential_t save_credential;
    void *credential_ctx;
    pkg_login_t login;
    atomic_bool stopping;
    bool worker_running;
};

// One JSON API call of the store. path is server-relative; json and body are exclusive.
typedef struct {
    claw_pkg_method_t method;
    const char *path;
    const cJSON *json;           // JSON request body, or NULL
    const claw_pkg_body_t *body; // Streamed binary request body, or NULL
    const char *token;           // Access token, or NULL
} pkg_api_request_t;

typedef struct {
    int status;
    cJSON *json;       // Parsed response body, or NULL
    const char *error; // Server error code of a failed call, or ""
    bool authorized;   // The request carried a token
} pkg_api_result_t;

/* claw_pkg.c */
void pkg_notify(claw_pkg_handle_t pkg);
void pkg_finish_job(claw_pkg_handle_t pkg, pkg_job_t *job, const pkg_outcome_t *outcome);
void pkg_job_progress(claw_pkg_handle_t pkg, pkg_job_t *job, const char *phase, uint64_t done, uint64_t total);
bool pkg_should_stop(claw_pkg_handle_t pkg, const pkg_job_t *job);
void pkg_outcome_fail(pkg_outcome_t *outcome, const char *code, const char *format, ...)
__attribute__((format(printf, 3, 4)));

/* pkg_net.c */
esp_err_t pkg_request(claw_pkg_handle_t pkg, pkg_job_t *job, const claw_pkg_request_t *request, size_t max_bytes,
                      char **out_body, size_t *out_length, int *out_status);
esp_err_t pkg_fetch(claw_pkg_handle_t pkg, pkg_job_t *job, const char *url, size_t max_bytes, char **out_body,
                    size_t *out_length, int *out_status);
bool pkg_backoff(claw_pkg_handle_t pkg, pkg_job_t *job, unsigned attempt);
bool pkg_status_retryable(int status);
esp_err_t pkg_package_url(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id, char *url, size_t size);
esp_err_t pkg_query_string(const claw_pkg_query_t *query, char **out);
void pkg_fail_transfer(pkg_outcome_t *outcome, esp_err_t err, int status);
bool pkg_is_sha256_hex(const char *text);

/* pkg_store.c */
esp_err_t pkg_store_path(claw_pkg_handle_t pkg, bool cache, const char *a, const char *b, char *out, size_t size);
esp_err_t pkg_receipts_save(claw_pkg_handle_t pkg);
cJSON *pkg_receipt_get(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id);
esp_err_t pkg_receipt_put(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id, cJSON *receipt);
bool pkg_receipt_drop(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id);
esp_err_t pkg_journal_write(claw_pkg_handle_t pkg, const cJSON *journal);
esp_err_t pkg_journal_clear(claw_pkg_handle_t pkg);
esp_err_t pkg_recover(claw_pkg_handle_t pkg);
void pkg_cache_evict(const char *directory, size_t max_files, const char *keep);
esp_err_t pkg_read_json(const char *path, cJSON **out);
esp_err_t pkg_write_json(const char *path, const cJSON *json);
const char *pkg_json_string(const cJSON *object, const char *key);

/* pkg_catalog.c */
void pkg_run_refresh(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);
void pkg_run_check(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);
void pkg_run_icon(claw_pkg_handle_t pkg, const char *url, uint32_t key, bool *ok);
uint32_t pkg_icon_key(const char *url);
esp_err_t pkg_icon_find(claw_pkg_handle_t pkg, uint32_t key, char *path, size_t size);

/* pkg_api.c */
esp_err_t pkg_api_call(claw_pkg_handle_t pkg, pkg_job_t *job, const pkg_api_request_t *request,
                       pkg_api_result_t *out);
bool pkg_api_ok(const pkg_api_result_t *result);
void pkg_api_result_free(pkg_api_result_t *result);
void pkg_api_fail(claw_pkg_handle_t pkg, pkg_outcome_t *outcome, esp_err_t err, const pkg_api_result_t *result);
void pkg_wipe(void *data, size_t size);

/* pkg_auth.c */
esp_err_t pkg_credential_init(claw_pkg_handle_t pkg, const claw_pkg_config_t *config);
void pkg_credential_free(claw_pkg_handle_t pkg);
esp_err_t pkg_credential_set(claw_pkg_handle_t pkg, const char *token, const char *account, bool save);
bool pkg_token_copy(claw_pkg_handle_t pkg, char out[CLAW_PKG_TOKEN_MAX_LEN + 1]);
void pkg_run_login(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome, bool *parked);
bool pkg_login_due(claw_pkg_handle_t pkg, TickType_t *wait);
void pkg_login_step(claw_pkg_handle_t pkg);
void pkg_login_abort(claw_pkg_handle_t pkg);
void pkg_run_logout(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);

/* pkg_publish.c */
void pkg_run_publish(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);
bool pkg_version_is_valid(const char *version);

/* pkg_install.c */
void pkg_run_install(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);
void pkg_run_remove(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome);
uint64_t pkg_max_bundle_bytes(const claw_pkg_installer_t *installer);
