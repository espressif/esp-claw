/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_bundle.h"
#include "claw_service_ref.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum byte length of an App or skill identifier, excluding NUL
 */
#define CLAW_PKG_ID_MAX_LEN 63

/**
 * @brief Buffer size of a package revision token, including NUL
 */
#define CLAW_PKG_REVISION_SIZE 16

/**
 * @brief Number of job slots; finished jobs stay visible until their slot is reused
 */
#define CLAW_PKG_MAX_JOBS 8

/**
 * @brief Buffer sizes of the error fields of claw_pkg_job_info_t
 */
#define CLAW_PKG_ERROR_CODE_SIZE    24
#define CLAW_PKG_ERROR_MESSAGE_SIZE 96

/**
 * @brief Buffer size of a package version string, including NUL
 */
#define CLAW_PKG_VERSION_SIZE 32

/**
 * @brief Maximum byte length of a store access token, excluding NUL
 */
#define CLAW_PKG_TOKEN_MAX_LEN 128

/**
 * @brief Buffer sizes of the fields of claw_pkg_account_t, including NUL
 */
#define CLAW_PKG_ACCOUNT_SIZE   64
#define CLAW_PKG_USER_CODE_SIZE 16
#define CLAW_PKG_URI_SIZE       192

/**
 * @brief Maximum byte length of publish notes, excluding NUL
 */
#define CLAW_PKG_NOTES_MAX_LEN 2000

/**
 * @brief Machine-readable job error codes reported in claw_pkg_job_info_t::error_code
 */
#define CLAW_PKG_ERR_NETWORK       "network"       /*!< Server unreachable or connection lost after retries */
#define CLAW_PKG_ERR_SERVER        "server"        /*!< Unexpected HTTP status or malformed server response */
#define CLAW_PKG_ERR_NOT_FOUND     "not_found"     /*!< Package has no published version */
#define CLAW_PKG_ERR_NOT_INSTALLED "not_installed" /*!< Removal target is not installed */
#define CLAW_PKG_ERR_BUILTIN       "builtin"       /*!< Read-only firmware package cannot be changed */
#define CLAW_PKG_ERR_LOCAL         "local_changes" /*!< Installed files differ from the store version */
#define CLAW_PKG_ERR_TOO_LARGE     "too_large"     /*!< Package exceeds the device limits */
#define CLAW_PKG_ERR_NO_SPACE      "no_space"      /*!< Not enough free storage */
#define CLAW_PKG_ERR_BAD_BUNDLE    "bad_bundle"    /*!< Bundle is malformed, damaged or unsupported */
#define CLAW_PKG_ERR_REJECTED      "rejected"      /*!< Device validation rejected the package contents */
#define CLAW_PKG_ERR_BUSY          "busy"          /*!< Package is in use, for example a running App */
#define CLAW_PKG_ERR_STORAGE       "storage"       /*!< Filesystem failure */
#define CLAW_PKG_ERR_NO_MEMORY     "no_memory"     /*!< Out of memory */
#define CLAW_PKG_ERR_CANCELLED     "cancelled"     /*!< Cancelled by a caller or by service shutdown */
#define CLAW_PKG_ERR_UNAUTHORIZED  "unauthorized"  /*!< Not signed in, or the store rejected the access token */
#define CLAW_PKG_ERR_DENIED        "denied"        /*!< The user declined the sign-in request */
#define CLAW_PKG_ERR_EXPIRED       "expired"       /*!< The sign-in code expired before it was approved */
#define CLAW_PKG_ERR_QUOTA         "quota"         /*!< The account has too many unpublished versions */
#define CLAW_PKG_ERR_ID_TAKEN      "id_taken"      /*!< Another author already published this package id */

/**
 * @brief Package kinds served by the store
 */
typedef enum {
    CLAW_PKG_KIND_APP = 0, /*!< Lua App package */
    CLAW_PKG_KIND_SKILL,   /*!< Agent skill package */
    CLAW_PKG_KIND_MAX,     /*!< Number of kinds; sentinel value */
} claw_pkg_kind_t;

/**
 * @brief Local presence of a package identifier
 */
typedef enum {
    CLAW_PKG_ABSENT = 0, /*!< No package with this identifier exists */
    CLAW_PKG_PRESENT,    /*!< A writable package exists */
    CLAW_PKG_BUILTIN,    /*!< A read-only firmware package owns this identifier */
} claw_pkg_presence_t;

/**
 * @brief Visitor of claw_pkg_installer_t::list(); receives each writable package id
 */
typedef void (*claw_pkg_visit_t)(void *arg, const char *id);

/**
 * @brief Backend that owns installed packages of one kind
 *
 *        presence(), list() and directory() may run on any task; the other callbacks run only on the package
 *        worker. Every callback is required. commit() and remove() report ESP_ERR_NOT_FINISHED while the package is in use,
 *        ESP_ERR_INVALID_STATE when the installed revision no longer matches, and ESP_ERR_INVALID_ARG,
 *        ESP_ERR_NOT_FOUND or ESP_ERR_INVALID_SIZE when the package contents are rejected.
 */
typedef struct {
    claw_bundle_limits_t limits;           /*!< Bundle limits enforced before files are written */
    claw_bundle_path_filter_t path_filter; /*!< Optional bundle path rule; receives ctx */
    claw_pkg_presence_t (*presence)(void *ctx, const char *id); /*!< Cheap presence probe, no hashing */
    esp_err_t (*installed_revision)(void *ctx, const char *id,
                                    char out[CLAW_PKG_REVISION_SIZE]); /*!< ESP_ERR_NOT_FOUND when absent */
    esp_err_t (*staged_revision)(void *ctx, const char *directory,
                                 char out[CLAW_PKG_REVISION_SIZE]); /*!< Revision the staged tree will have */
    esp_err_t (*commit)(void *ctx, const char *id, const char *directory,
                        const char *expected_revision); /*!< Move a complete staged tree into place; NULL creates */
    esp_err_t (*remove)(void *ctx, const char *id);     /*!< Delete an installed writable package */
    esp_err_t (*recover)(void *ctx, const char *id);    /*!< Settle a commit interrupted by a reset */
    esp_err_t (*list)(void *ctx, claw_pkg_visit_t visit, void *arg); /*!< Visit every writable package */
    esp_err_t (*directory)(void *ctx, const char *id, char *out,
                           size_t size); /*!< Path of a writable package directory */
    void *ctx;                                          /*!< Backend context passed to every callback */
} claw_pkg_installer_t;

/**
 * @brief Receiver of one HTTP response
 */
typedef struct {
    esp_err_t (*begin)(void *ctx, int status, int64_t content_length); /*!< Final response headers; -1 when unknown */
    esp_err_t (*data)(void *ctx, const void *data, size_t length);      /*!< Body chunk; non-ESP_OK aborts the request */
    void *ctx;                                                          /*!< Receiver context */
} claw_pkg_sink_t;

/**
 * @brief Request body produced on demand
 */
typedef struct {
    uint64_t length;                                                             /*!< Exact body size in bytes */
    esp_err_t (*read)(void *ctx, void *buffer, size_t capacity, size_t *length); /*!< Next bytes; 0 at the end */
    void *ctx;                                                                   /*!< Body context */
} claw_pkg_body_t;

/**
 * @brief HTTP methods used by the package worker
 */
typedef enum {
    CLAW_PKG_METHOD_GET = 0, /*!< GET */
    CLAW_PKG_METHOD_POST,    /*!< POST */
    CLAW_PKG_METHOD_PUT,     /*!< PUT */
} claw_pkg_method_t;

/**
 * @brief One HTTP request of the package worker
 */
typedef struct {
    claw_pkg_method_t method;    /*!< Request method */
    const char *url;             /*!< Absolute URL */
    uint64_t offset;             /*!< GET only: sends `Range: bytes=<offset>-` when non-zero */
    const char *authorization;   /*!< Complete Authorization header value, or NULL; never logged */
    const char *content_type;    /*!< Content type of body, or NULL */
    const claw_pkg_body_t *body; /*!< Request body, or NULL */
} claw_pkg_request_t;

/**
 * @brief HTTP transport used by the package worker
 *
 *        perform() follows redirects only for GET requests without authorization, calls begin() once before any
 *        data() and delivers error bodies too. It returns ESP_OK after the complete body was delivered, the first
 *        body or sink error, or a transport error. Only the package worker task calls it.
 */
typedef struct {
    esp_err_t (*perform)(void *ctx, const claw_pkg_request_t *request, const claw_pkg_sink_t *sink);
    void *ctx; /*!< Transport context */
} claw_pkg_transport_t;

/**
 * @brief Persists the store credential; called from the package worker after sign-in, sign-out or rejection
 *
 *        Empty strings clear the credential. The token is secret and must never be logged.
 */
typedef esp_err_t (*claw_pkg_save_credential_t)(void *ctx, const char *token, const char *account);

/**
 * @brief Package manager configuration
 */
typedef struct {
    const char *server_url;                                  /*!< Store base URL without trailing slash; copied */
    const char *data_dir;                                    /*!< Persistent receipts directory; copied */
    const char *cache_dir;                                   /*!< Discardable staging and cache directory; copied */
    claw_pkg_transport_t transport;                          /*!< Borrowed until claw_pkg_delete() */
    claw_pkg_installer_t installers[CLAW_PKG_KIND_MAX];      /*!< Borrowed until claw_pkg_delete() */
    esp_err_t (*free_space)(void *ctx, uint64_t *free_bytes); /*!< Optional free space probe of cache_dir */
    void *free_space_ctx;                                    /*!< Context passed to free_space */
    const char *client_name;                                 /*!< Device name shown when a sign-in is approved */
    const char *token;                                       /*!< Saved access token, or NULL; copied */
    const char *account;                                     /*!< Account that owns token, or NULL; copied */
    claw_pkg_save_credential_t save_credential;              /*!< Optional credential persistence */
    void *credential_ctx;                                    /*!< Context passed to save_credential */
    uint32_t task_stack;                                     /*!< Worker stack bytes, internal RAM */
    uint32_t task_priority;                                  /*!< Worker task priority */
} claw_pkg_config_t;

#define CLAW_PKG_DEFAULT_CONFIG() { \
    .task_stack = 8192,             \
    .task_priority = 4,             \
}

/**
 * @brief Job actions
 */
typedef enum {
    CLAW_PKG_ACTION_REFRESH = 0, /*!< Fetch one catalog page into the cache */
    CLAW_PKG_ACTION_CHECK,       /*!< Look up the latest version of every installed package of a kind */
    CLAW_PKG_ACTION_INSTALL,     /*!< Install or update a package to its latest version */
    CLAW_PKG_ACTION_REMOVE,      /*!< Uninstall a package */
    CLAW_PKG_ACTION_LOGIN,       /*!< Sign in to the store with a code approved on another device */
    CLAW_PKG_ACTION_LOGOUT,      /*!< Sign out and revoke the access token */
    CLAW_PKG_ACTION_PUBLISH,     /*!< Upload a writable package and submit it for review */
} claw_pkg_action_t;

/**
 * @brief Job states
 */
typedef enum {
    CLAW_PKG_JOB_QUEUED = 0, /*!< Waiting for the worker */
    CLAW_PKG_JOB_RUNNING,    /*!< Being executed */
    CLAW_PKG_JOB_DONE,       /*!< Finished successfully */
    CLAW_PKG_JOB_FAILED,     /*!< Finished with error_code set */
    CLAW_PKG_JOB_CANCELLED,  /*!< Cancelled before completion */
} claw_pkg_job_state_t;

/**
 * @brief Snapshot of one job
 */
typedef struct {
    uint32_t id;                                    /*!< Job identifier, never 0 */
    claw_pkg_action_t action;                       /*!< Requested action */
    claw_pkg_kind_t kind;                           /*!< Package kind */
    claw_pkg_job_state_t state;                     /*!< Current state */
    char package[CLAW_PKG_ID_MAX_LEN + 1];          /*!< Package identifier; empty when not package-specific */
    char version[CLAW_PKG_VERSION_SIZE];            /*!< Publish: requested, then uploaded version */
    const char *phase;                              /*!< Static phase name of a running job, or NULL */
    const char *result;                             /*!< Static outcome of a finished job, or NULL */
    uint64_t done;                                  /*!< Transferred bytes of the current phase */
    uint64_t total;                                 /*!< Expected bytes of the current phase, 0 when unknown */
    char error_code[CLAW_PKG_ERROR_CODE_SIZE];      /*!< CLAW_PKG_ERR_* when failed or cancelled */
    char error_message[CLAW_PKG_ERROR_MESSAGE_SIZE]; /*!< Human-readable failure detail */
} claw_pkg_job_info_t;

/**
 * @brief Catalog query; NULL or empty strings and zero numbers are omitted
 */
typedef struct {
    claw_pkg_kind_t kind; /*!< Package kind */
    uint32_t page;        /*!< 1-based page, 0 selects the first page */
    const char *q;        /*!< Free-text search */
    const char *category; /*!< Category filter */
    const char *lang;     /*!< Preferred description language, for example "zh-cn" */
} claw_pkg_query_t;

/**
 * @brief Change listener invoked from the worker or a caller task after job or cache changes
 *
 *        Must not block or call back into the package manager.
 */
typedef void (*claw_pkg_listener_t)(void *ctx);

/**
 * @brief Store account state
 */
typedef struct {
    bool signed_in;                                /*!< An access token is held */
    char account[CLAW_PKG_ACCOUNT_SIZE];           /*!< Account handle, empty when unknown */
    char user_code[CLAW_PKG_USER_CODE_SIZE];       /*!< Code to approve while a sign-in waits, else empty */
    char verification_uri[CLAW_PKG_URI_SIZE];      /*!< Page that approves user_code, else empty */
} claw_pkg_account_t;

typedef struct claw_pkg_t *claw_pkg_handle_t;

/**
 * @brief Create the package manager, settle an interrupted install and start its worker
 *
 * @param[in]  config  Configuration
 * @param[out] out     Created handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid configuration
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - ESP_FAIL             Receipts or cache directories cannot be prepared
 */
esp_err_t claw_pkg_create(const claw_pkg_config_t *config, claw_pkg_handle_t *out);

/**
 * @brief Get the stable service reference bound to this package manager
 *
 * @param[in] handle  Package manager, may be NULL
 *
 * @return Borrowed reference, or NULL if handle is NULL
 */
claw_service_ref_handle_t claw_pkg_get_ref(claw_pkg_handle_t handle);

/**
 * @brief Reject new jobs, cancel queued and running jobs, join the worker and drain reference borrowers
 *
 *        Installers and transport are no longer called once this returns ESP_OK, and the reference accepts no
 *        new lease. Registered listeners stay valid until removed. Cancel Lua work first so waits holding a lease
 *        return.
 *
 * @param[in] handle      Package manager
 * @param[in] timeout_ms  Maximum time to wait for the worker and borrowers, in milliseconds
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      The worker or a borrower did not finish in time; retry later
 */
esp_err_t claw_pkg_stop(claw_pkg_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete a stopped package manager and its reference
 *
 * @note Call after every holder of the reference or a listener, such as the Lua runtime, has been deleted.
 *
 * @param[in] handle  Package manager
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  claw_pkg_stop() has not completed, a listener is registered or the reference is
 *                                still borrowed
 */
esp_err_t claw_pkg_delete(claw_pkg_handle_t handle);

/**
 * @brief Queue a catalog page refresh
 *
 * @param[in]  handle  Package manager
 * @param[in]  query   Catalog query
 * @param[out] job     Created job identifier
 *
 * @return
 *       - ESP_OK                 Job queued
 *       - ESP_ERR_INVALID_ARG    Invalid arguments or query fields
 *       - ESP_ERR_NO_MEM         Out of memory, or every job slot is active
 *       - ESP_ERR_INVALID_STATE  Package manager is stopping
 */
esp_err_t claw_pkg_refresh(claw_pkg_handle_t handle, const claw_pkg_query_t *query, uint32_t *job);

/**
 * @brief Queue an update check of every installed store package of a kind
 *
 * @return Same as claw_pkg_refresh()
 */
esp_err_t claw_pkg_check(claw_pkg_handle_t handle, claw_pkg_kind_t kind, uint32_t *job);

/**
 * @brief Queue installation or update of a package to its latest published version
 *
 * @param[in]  handle   Package manager
 * @param[in]  kind     Package kind
 * @param[in]  id       Package identifier
 * @param[in]  replace  Also replace a package with local changes or one not installed from the store
 * @param[out] job      Created job identifier
 *
 * @return Same as claw_pkg_refresh(); ESP_ERR_INVALID_STATE also when the same package already has an active job
 */
esp_err_t claw_pkg_install(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, bool replace,
                           uint32_t *job);

/**
 * @brief Queue removal of a writable package
 *
 * @return Same as claw_pkg_install()
 */
esp_err_t claw_pkg_remove(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, uint32_t *job);

/**
 * @brief Queue a sign-in; the job waits for approval of the code reported by claw_pkg_account()
 *
 *        Other jobs keep running while the sign-in waits. A successful sign-in replaces the held credential and
 *        passes it to save_credential.
 *
 * @return Same as claw_pkg_refresh(); ESP_ERR_INVALID_STATE also when a sign-in is already active
 */
esp_err_t claw_pkg_login(claw_pkg_handle_t handle, uint32_t *job);

/**
 * @brief Queue a sign-out: forgets the credential at once and revokes the token when the store is reachable
 *
 * @return Same as claw_pkg_refresh()
 */
esp_err_t claw_pkg_logout(claw_pkg_handle_t handle, uint32_t *job);

/**
 * @brief Queue upload of a writable package to the signed-in account and its submission for review
 *
 *        The store project is found by package id or created. Without a version the next patch version of the
 *        project is used, or 1.0.0 for the first upload.
 *
 * @param[in]  handle   Package manager
 * @param[in]  kind     Package kind
 * @param[in]  id       Package identifier
 * @param[in]  version  SemVer to publish, or NULL to pick the next one
 * @param[in]  notes    Release notes of at most CLAW_PKG_NOTES_MAX_LEN bytes, or NULL
 * @param[out] job      Created job identifier
 *
 * @return Same as claw_pkg_install()
 */
esp_err_t claw_pkg_publish(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, const char *version,
                           const char *notes, uint32_t *job);

/**
 * @brief Replace the held credential, for example after the user cleared it in the settings
 *
 *        Does not call save_credential.
 *
 * @param[in] handle   Package manager
 * @param[in] token    Access token of at most CLAW_PKG_TOKEN_MAX_LEN bytes; NULL or empty signs out
 * @param[in] account  Account handle, or NULL
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL or token is too long
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_pkg_set_credential(claw_pkg_handle_t handle, const char *token, const char *account);

/**
 * @brief Copy the account state
 *
 * @return ESP_OK, or ESP_ERR_INVALID_ARG
 */
esp_err_t claw_pkg_account(claw_pkg_handle_t handle, claw_pkg_account_t *out);

/**
 * @brief Build the JSON array of writable packages of a kind
 *
 *        Each entry has id and source: "store" when installed from the store, otherwise "local".
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid arguments
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from the installer list() callback
 */
esp_err_t claw_pkg_local(claw_pkg_handle_t handle, claw_pkg_kind_t kind, char **out_json);

/**
 * @brief Request cancellation of a queued or running job
 *
 * @return
 *       - ESP_OK                 Cancellation requested, or the job already finished
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_NOT_FOUND      Unknown job
 */
esp_err_t claw_pkg_cancel(claw_pkg_handle_t handle, uint32_t job);

/**
 * @brief Copy the snapshot of one job
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 *       - ESP_ERR_NOT_FOUND    Unknown job, or its slot was reused
 */
esp_err_t claw_pkg_job(claw_pkg_handle_t handle, uint32_t job, claw_pkg_job_info_t *out);

/**
 * @brief Copy every known job, oldest first
 *
 * @param[in]  handle  Package manager
 * @param[out] out     Array of at least CLAW_PKG_MAX_JOBS entries
 * @param[out] count   Number of filled entries
 *
 * @return ESP_OK, or ESP_ERR_INVALID_ARG
 */
esp_err_t claw_pkg_jobs(claw_pkg_handle_t handle, claw_pkg_job_info_t *out, size_t *count);

/**
 * @brief Build the cached catalog page of a query, annotated with local install state
 *
 *        Every item carries a `state` of "available", "installed", "update", "local", "builtin" or "too_large".
 *
 * @param[in]  handle    Package manager
 * @param[in]  query     Catalog query previously refreshed
 * @param[out] out_json  malloc()-owned JSON object; free with free()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid arguments
 *       - ESP_ERR_NOT_FOUND    The query was never refreshed or its cache was evicted
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - ESP_FAIL             Cache unreadable
 */
esp_err_t claw_pkg_catalog(claw_pkg_handle_t handle, const claw_pkg_query_t *query, char **out_json);

/**
 * @brief Build the JSON array of store-installed packages of a kind
 *
 *        Each entry has id, version, version_id, project_id and, after a check or refresh, latest_version and
 *        update.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid arguments
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_pkg_installed(claw_pkg_handle_t handle, claw_pkg_kind_t kind, char **out_json);

/**
 * @brief Resolve a cached icon, queueing a background download when it is missing
 *
 * @param[in]  handle  Package manager
 * @param[in]  url     Icon URL from a catalog item
 * @param[out] path    Local icon path on success
 * @param[in]  size    Capacity of path
 *
 * @return
 *       - ESP_OK                 Cached icon path written
 *       - ESP_ERR_NOT_FOUND      Download queued or in progress; listeners fire when it finishes
 *       - ESP_ERR_INVALID_ARG    Invalid arguments or URL not served by the store
 *       - ESP_ERR_INVALID_SIZE   path is too small
 *       - ESP_ERR_INVALID_STATE  The icon failed to download earlier
 */
esp_err_t claw_pkg_icon(claw_pkg_handle_t handle, const char *url, char *path, size_t size);

/**
 * @brief Register a change listener
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or listener is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_pkg_add_listener(claw_pkg_handle_t handle, claw_pkg_listener_t listener, void *ctx);

/**
 * @brief Unregister a change listener; no call to it is in progress when this returns
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG or ESP_ERR_NOT_FOUND
 */
esp_err_t claw_pkg_remove_listener(claw_pkg_handle_t handle, claw_pkg_listener_t listener, void *ctx);

/**
 * @brief Parse a kind name ("app" or "skill")
 *
 * @return true and *out set on success
 */
bool claw_pkg_kind_from_name(const char *name, claw_pkg_kind_t *out);

/**
 * @brief Get the wire name of a kind
 *
 * @return "app", "skill", or NULL when out of range
 */
const char *claw_pkg_kind_name(claw_pkg_kind_t kind);

/**
 * @brief Check whether a string is a valid package identifier: 1..63 bytes of [A-Za-z0-9_-]
 */
bool claw_pkg_id_is_valid(const char *id);

#ifdef __cplusplus
}
#endif
