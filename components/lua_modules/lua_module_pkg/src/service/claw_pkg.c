/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_task.h"
#include "claw_utils_file.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "claw_pkg";

static const char *const s_kind_names[CLAW_PKG_KIND_MAX] = {"app", "skill"};

bool claw_pkg_kind_from_name(const char *name, claw_pkg_kind_t *out)
{
    for (int i = 0; name && out && i < CLAW_PKG_KIND_MAX; ++i) {
        if (!strcmp(name, s_kind_names[i])) {
            *out = (claw_pkg_kind_t)i;
            return true;
        }
    }
    return false;
}

const char *claw_pkg_kind_name(claw_pkg_kind_t kind)
{
    return (unsigned)kind < CLAW_PKG_KIND_MAX ? s_kind_names[kind] : NULL;
}

bool claw_pkg_id_is_valid(const char *id)
{
    size_t length = id ? strlen(id) : 0;
    if (!length || length > CLAW_PKG_ID_MAX_LEN) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

/* --- Job table and notifications --- */

void pkg_notify(claw_pkg_handle_t pkg)
{
    xSemaphoreTake(pkg->listener_lock, portMAX_DELAY);
    for (pkg_listener_t *item = pkg->listeners; item; item = item->next) {
        item->callback(item->ctx);
    }
    xSemaphoreGive(pkg->listener_lock);
}

void pkg_job_progress(claw_pkg_handle_t pkg, pkg_job_t *job, const char *phase, uint64_t done, uint64_t total)
{
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    job->info.phase = phase;
    job->info.done = done;
    job->info.total = total;
    xSemaphoreGive(pkg->lock);
    pkg_notify(pkg);
}

bool pkg_should_stop(claw_pkg_handle_t pkg, const pkg_job_t *job)
{
    return atomic_load(&pkg->stopping) || (job && atomic_load(&job->cancel));
}

void pkg_outcome_fail(pkg_outcome_t *outcome, const char *code, const char *format, ...)
{
    if (outcome->code) {
        return; // Keep the first, most specific failure.
    }
    outcome->code = code;
    va_list args;
    va_start(args, format);
    vsnprintf(outcome->message, sizeof(outcome->message), format, args);
    va_end(args);
}

static pkg_job_t *find_job(claw_pkg_handle_t pkg, uint32_t id)
{
    for (size_t i = 0; id && i < CLAW_PKG_MAX_JOBS; ++i) {
        if (pkg->jobs[i].used && pkg->jobs[i].info.id == id) {
            return &pkg->jobs[i];
        }
    }
    return NULL;
}

static bool job_active(const pkg_job_t *job)
{
    return job->used && (job->info.state == CLAW_PKG_JOB_QUEUED || job->info.state == CLAW_PKG_JOB_RUNNING);
}

static void release_job(pkg_job_t *job)
{
    free(job->query);
    free(job->notes);
    memset(job, 0, sizeof(*job));
}

// Reuses a free slot, else the oldest finished one. Caller holds the lock.
static pkg_job_t *claim_slot(claw_pkg_handle_t pkg)
{
    pkg_job_t *oldest = NULL;
    for (size_t i = 0; i < CLAW_PKG_MAX_JOBS; ++i) {
        pkg_job_t *job = &pkg->jobs[i];
        if (!job->used) {
            return job;
        }
        if (!job_active(job) && (!oldest || job->info.id < oldest->info.id)) {
            oldest = job;
        }
    }
    if (oldest) {
        release_job(oldest);
    }
    return oldest;
}

// Queues a copy of request, taking ownership of its query and notes.
static esp_err_t submit(claw_pkg_handle_t pkg, pkg_job_t *request, uint32_t *out)
{
    const claw_pkg_job_info_t *info = &request->info;
    esp_err_t err = ESP_OK;
    pkg_job_t *job = NULL;
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    if (atomic_load(&pkg->stopping)) {
        err = ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; err == ESP_OK && i < CLAW_PKG_MAX_JOBS; ++i) {
        const pkg_job_t *other = &pkg->jobs[i];
        bool same_package = info->package[0] && other->info.kind == info->kind &&
                            !strcmp(other->info.package, info->package);
        bool second_login = info->action == CLAW_PKG_ACTION_LOGIN && other->info.action == CLAW_PKG_ACTION_LOGIN;
        if (job_active(other) && (same_package || second_login)) {
            err = ESP_ERR_INVALID_STATE;
        }
    }
    if (err == ESP_OK && !(job = claim_slot(pkg))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        if (++pkg->next_job == 0) {
            pkg->next_job = 1; // 0 is never a valid job identifier.
        }
        job->used = true;
        job->query = request->query;
        job->notes = request->notes;
        request->query = NULL;
        request->notes = NULL;
        job->replace = request->replace;
        atomic_init(&job->cancel, false);
        job->info = *info;
        job->info.id = pkg->next_job;
        job->info.state = CLAW_PKG_JOB_QUEUED;
        *out = job->info.id;
    }
    xSemaphoreGive(pkg->lock);
    free(request->query);
    free(request->notes);
    request->query = NULL;
    request->notes = NULL;
    if (err == ESP_OK) {
        xSemaphoreGive(pkg->wake);
        pkg_notify(pkg);
    }
    return err;
}

/* --- Worker --- */

void pkg_finish_job(claw_pkg_handle_t pkg, pkg_job_t *job, const pkg_outcome_t *outcome)
{
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    claw_pkg_job_info_t *info = &job->info;
    info->phase = NULL;
    if (pkg_should_stop(pkg, job) && outcome->code) {
        info->state = CLAW_PKG_JOB_CANCELLED;
        strlcpy(info->error_code, CLAW_PKG_ERR_CANCELLED, sizeof(info->error_code));
    } else if (outcome->code) {
        info->state = CLAW_PKG_JOB_FAILED;
        strlcpy(info->error_code, outcome->code, sizeof(info->error_code));
        strlcpy(info->error_message, outcome->message, sizeof(info->error_message));
    } else {
        info->state = CLAW_PKG_JOB_DONE;
        info->result = outcome->result;
    }
    free(job->query);
    free(job->notes);
    job->query = NULL;
    job->notes = NULL;
    xSemaphoreGive(pkg->lock);
    if (outcome->code && info->package[0]) {
        ESP_LOGW(TAG, "Job %u %s %s failed: %s %s", (unsigned)info->id, claw_pkg_kind_name(info->kind), info->package,
                 outcome->code, outcome->message);
    } else if (outcome->code) {
        ESP_LOGW(TAG, "Job %u failed: %s %s", (unsigned)info->id, outcome->code, outcome->message);
    }
    pkg_notify(pkg);
}

static void run_job(claw_pkg_handle_t pkg, pkg_job_t *job)
{
    pkg_outcome_t outcome = {0};
    bool parked = false;
    switch (job->info.action) {
    case CLAW_PKG_ACTION_REFRESH:
        pkg_run_refresh(pkg, job, &outcome);
        break;
    case CLAW_PKG_ACTION_CHECK:
        pkg_run_check(pkg, job, &outcome);
        break;
    case CLAW_PKG_ACTION_INSTALL:
        pkg_run_install(pkg, job, &outcome);
        break;
    case CLAW_PKG_ACTION_REMOVE:
        pkg_run_remove(pkg, job, &outcome);
        break;
    case CLAW_PKG_ACTION_LOGIN:
        pkg_run_login(pkg, job, &outcome, &parked);
        break;
    case CLAW_PKG_ACTION_LOGOUT:
        pkg_run_logout(pkg, job, &outcome);
        break;
    case CLAW_PKG_ACTION_PUBLISH:
        pkg_run_publish(pkg, job, &outcome);
        break;
    }
    if (parked) {
        return; // The sign-in waits for approval; pkg_login_step() finishes it.
    }
    if (!outcome.code && pkg_should_stop(pkg, job)) {
        pkg_outcome_fail(&outcome, CLAW_PKG_ERR_CANCELLED, "cancelled");
    }
    pkg_finish_job(pkg, job, &outcome);
}

// Takes the oldest queued job, or else a queued icon. Caller holds the lock.
static pkg_job_t *next_job(claw_pkg_handle_t pkg)
{
    pkg_job_t *next = NULL;
    for (size_t i = 0; i < CLAW_PKG_MAX_JOBS; ++i) {
        pkg_job_t *job = &pkg->jobs[i];
        if (job->used && job->info.state == CLAW_PKG_JOB_QUEUED && (!next || job->info.id < next->info.id)) {
            next = job;
        }
    }
    if (next) {
        next->info.state = CLAW_PKG_JOB_RUNNING;
        next->info.phase = NULL;
    }
    return next;
}

static pkg_icon_t *next_icon(claw_pkg_handle_t pkg)
{
    for (size_t i = 0; i < PKG_ICON_SLOTS; ++i) {
        if (pkg->icons[i].state == PKG_ICON_QUEUED) {
            pkg->icons[i].state = PKG_ICON_RUNNING;
            return &pkg->icons[i];
        }
    }
    return NULL;
}

static void run_icon(claw_pkg_handle_t pkg, pkg_icon_t *icon)
{
    bool ok = false;
    pkg_run_icon(pkg, icon->url, icon->key, &ok);
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    if (ok) {
        free(icon->url);
        memset(icon, 0, sizeof(*icon));
    } else {
        icon->state = PKG_ICON_FAILED;
    }
    xSemaphoreGive(pkg->lock);
    pkg_notify(pkg);
}

static void worker(void *arg)
{
    claw_pkg_handle_t pkg = arg;
    while (!atomic_load(&pkg->stopping)) {
        TickType_t wait = portMAX_DELAY;
        if (pkg_login_due(pkg, &wait)) {
            pkg_login_step(pkg);
            continue;
        }
        xSemaphoreTake(pkg->lock, portMAX_DELAY);
        pkg_job_t *job = next_job(pkg);
        pkg_icon_t *icon = job ? NULL : next_icon(pkg);
        xSemaphoreGive(pkg->lock);
        if (job) {
            pkg_notify(pkg);
            run_job(pkg, job);
        } else if (icon) {
            run_icon(pkg, icon);
        } else {
            xSemaphoreTake(pkg->wake, wait);
        }
    }
    xSemaphoreGive(pkg->exited);
    claw_task_delete(NULL);
}

/* --- Lifecycle --- */

static void pkg_free(claw_pkg_handle_t pkg)
{
    for (size_t i = 0; i < CLAW_PKG_MAX_JOBS; ++i) {
        release_job(&pkg->jobs[i]);
    }
    for (size_t i = 0; i < PKG_ICON_SLOTS; ++i) {
        free(pkg->icons[i].url);
        pkg->icons[i].url = NULL;
    }
    while (pkg->listeners) {
        pkg_listener_t *next = pkg->listeners->next;
        free(pkg->listeners);
        pkg->listeners = next;
    }
    if (pkg->ref) {
        (void)claw_service_ref_delete(pkg->ref);
    }
    SemaphoreHandle_t semaphores[] = {pkg->lock, pkg->listener_lock, pkg->wake, pkg->exited};
    for (size_t i = 0; i < sizeof(semaphores) / sizeof(semaphores[0]); ++i) {
        if (semaphores[i]) {
            vSemaphoreDelete(semaphores[i]);
        }
    }
    cJSON_Delete(pkg->receipts);
    pkg_credential_free(pkg);
    free(pkg->server_url);
    free(pkg->data_dir);
    free(pkg->cache_dir);
    free(pkg);
}

static bool config_valid(const claw_pkg_config_t *config)
{
    if (!config->server_url || strncmp(config->server_url, "http", 4) || !config->data_dir || !config->data_dir[0] ||
            !config->cache_dir || !config->cache_dir[0] || !config->transport.perform || !config->task_stack ||
            (config->client_name && strlen(config->client_name) > PKG_CLIENT_NAME_MAX_LEN)) {
        return false;
    }
    size_t url_length = strlen(config->server_url);
    if (!url_length || config->server_url[url_length - 1] == '/') {
        return false;
    }
    for (int i = 0; i < CLAW_PKG_KIND_MAX; ++i) {
        const claw_pkg_installer_t *installer = &config->installers[i];
        if (!installer->presence || !installer->installed_revision || !installer->staged_revision ||
                !installer->commit || !installer->remove || !installer->recover || !installer->list ||
                !installer->directory) {
            return false;
        }
    }
    return true;
}

static esp_err_t clear_staging_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;
    }
    if (!S_ISDIR(st.st_mode)) {
        return claw_utils_file_remove_tree(path, PKG_TREE_DEPTH);
    }
    // Keep the empty staging directory itself so clean boots avoid allocating a new dir on LittleFS.
    DIR *dir = opendir(path);
    if (!dir) {
        return ESP_FAIL;
    }
    esp_err_t err = ESP_OK;
    for (struct dirent * entry; (entry = readdir(dir));) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        char child[PKG_PATH_SIZE];
        int length = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (length <= 0 || (size_t)length >= sizeof(child)) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        err = claw_utils_file_remove_tree(child, PKG_TREE_DEPTH);
        if (err != ESP_OK) {
            break;
        }
    }
    closedir(dir);
    return err;
}

static esp_err_t prepare_directories(claw_pkg_handle_t pkg)
{
    char path[PKG_PATH_SIZE];
    // Staged trees never survive a reboot; recovery has already settled the journal.
    ESP_RETURN_ON_ERROR(pkg_store_path(pkg, true, PKG_STAGING_DIR, NULL, path, sizeof(path)), TAG, "staging path");
    esp_err_t err = clear_staging_dir(path);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Stale staging cleanup failed: %s", esp_err_to_name(err));
    }
    static const char *const dirs[] = {PKG_STAGING_DIR, PKG_CATALOG_DIR, PKG_ICONS_DIR};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        ESP_RETURN_ON_ERROR(pkg_store_path(pkg, true, dirs[i], "x", path, sizeof(path)), TAG, "cache path");
        ESP_RETURN_ON_ERROR(claw_utils_file_make_parent_dirs(path), TAG, "Create %s", dirs[i]);
    }
    ESP_RETURN_ON_ERROR(pkg_store_path(pkg, false, PKG_RECEIPTS_FILE, NULL, path, sizeof(path)), TAG, "data path");
    return claw_utils_file_make_parent_dirs(path);
}

esp_err_t claw_pkg_create(const claw_pkg_config_t *config, claw_pkg_handle_t *out)
{
    ESP_RETURN_ON_FALSE(config && out && config_valid(config), ESP_ERR_INVALID_ARG, TAG, "invalid config");
    *out = NULL;
    claw_pkg_handle_t pkg = calloc(1, sizeof(*pkg));
    ESP_RETURN_ON_FALSE(pkg, ESP_ERR_NO_MEM, TAG, "no memory");
    pkg->server_url = strdup(config->server_url);
    pkg->data_dir = strdup(config->data_dir);
    pkg->cache_dir = strdup(config->cache_dir);
    pkg->transport = config->transport;
    memcpy(pkg->installers, config->installers, sizeof(pkg->installers));
    pkg->free_space = config->free_space;
    pkg->free_space_ctx = config->free_space_ctx;
    pkg->lock = xSemaphoreCreateMutex();
    pkg->listener_lock = xSemaphoreCreateMutex();
    pkg->wake = xSemaphoreCreateBinary();
    pkg->exited = xSemaphoreCreateBinary();
    atomic_init(&pkg->stopping, false);
    esp_err_t err = ESP_OK;
    if (!pkg->server_url || !pkg->data_dir || !pkg->cache_dir || !pkg->lock || !pkg->listener_lock || !pkg->wake ||
            !pkg->exited) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = pkg_credential_init(pkg, config);
    }
    if (err == ESP_OK) {
        err = claw_service_ref_create(&pkg->ref);
    }
    if (err == ESP_OK) {
        err = pkg_recover(pkg);
    }
    if (err == ESP_OK) {
        err = prepare_directories(pkg);
    }
    if (err == ESP_OK) {
        const claw_task_config_t task = {
            .name = "claw_pkg", .stack_size = config->task_stack, .priority = config->task_priority,
            .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY, // Writes flash
        };
        err = claw_task_create(&task, worker, pkg, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        pkg->worker_running = true;
        err = claw_service_ref_set(pkg->ref, pkg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "create failed: %s", esp_err_to_name(err));
        if (pkg->worker_running) {
            (void)claw_pkg_stop(pkg, PKG_WAIT_FOREVER);
        }
        pkg_free(pkg);
        return err;
    }
    *out = pkg;
    return ESP_OK;
}

claw_service_ref_handle_t claw_pkg_get_ref(claw_pkg_handle_t handle)
{
    return handle ? handle->ref : NULL;
}

static uint32_t remaining_ms(int64_t start_us, uint32_t timeout_ms)
{
    if (timeout_ms == PKG_WAIT_FOREVER) {
        return timeout_ms;
    }
    const int64_t elapsed_ms = (esp_timer_get_time() - start_us) / 1000;
    return elapsed_ms >= timeout_ms ? 0 : timeout_ms - (uint32_t)elapsed_ms;
}

static esp_err_t join_worker(claw_pkg_handle_t handle, uint32_t timeout_ms)
{
    if (!handle->worker_running) {
        return ESP_OK;
    }
    xSemaphoreGive(handle->wake);
    TickType_t wait = timeout_ms == PKG_WAIT_FOREVER ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    ESP_RETURN_ON_FALSE(xSemaphoreTake(handle->exited, wait) == pdTRUE, ESP_ERR_TIMEOUT, TAG, "Join package worker");
    handle->worker_running = false;
    pkg_login_abort(handle);
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    for (size_t i = 0; i < CLAW_PKG_MAX_JOBS; ++i) {
        pkg_job_t *job = &handle->jobs[i];
        if (job_active(job)) {
            job->info.state = CLAW_PKG_JOB_CANCELLED;
            strlcpy(job->info.error_code, CLAW_PKG_ERR_CANCELLED, sizeof(job->info.error_code));
        }
    }
    xSemaphoreGive(handle->lock);
    pkg_notify(handle);
    return ESP_OK;
}

esp_err_t claw_pkg_stop(claw_pkg_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    const int64_t start_us = esp_timer_get_time();
    atomic_store(&handle->stopping, true);
    ESP_RETURN_ON_ERROR(join_worker(handle, timeout_ms), TAG, "Stop package worker");
    return claw_service_ref_quiesce(handle->ref, remaining_ms(start_us, timeout_ms));
}

esp_err_t claw_pkg_delete(claw_pkg_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    ESP_RETURN_ON_FALSE(!handle->worker_running, ESP_ERR_INVALID_STATE, TAG, "worker still running");
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    const bool listening = handle->listeners != NULL;
    xSemaphoreGive(handle->listener_lock);
    ESP_RETURN_ON_FALSE(!listening, ESP_ERR_INVALID_STATE, TAG, "listeners still registered");
    ESP_RETURN_ON_ERROR(claw_service_ref_delete(handle->ref), TAG, "Delete package reference");
    handle->ref = NULL;
    pkg_free(handle);
    return ESP_OK;
}

/* --- Requests --- */

static bool kind_valid(claw_pkg_kind_t kind)
{
    return (unsigned)kind < CLAW_PKG_KIND_MAX;
}

esp_err_t claw_pkg_refresh(claw_pkg_handle_t handle, const claw_pkg_query_t *query, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && query && kind_valid(query->kind) && job, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    char *text = NULL;
    ESP_RETURN_ON_ERROR(pkg_query_string(query, &text), TAG, "invalid query");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_REFRESH, .kind = query->kind}, .query = text};
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_check(claw_pkg_handle_t handle, claw_pkg_kind_t kind, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && kind_valid(kind) && job, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_CHECK, .kind = kind}};
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_install(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, bool replace,
                           uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && kind_valid(kind) && claw_pkg_id_is_valid(id) && job, ESP_ERR_INVALID_ARG, TAG,
                        "invalid args");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_INSTALL, .kind = kind}, .replace = replace};
    strlcpy(request.info.package, id, sizeof(request.info.package));
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_remove(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && kind_valid(kind) && claw_pkg_id_is_valid(id) && job, ESP_ERR_INVALID_ARG, TAG,
                        "invalid args");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_REMOVE, .kind = kind}};
    strlcpy(request.info.package, id, sizeof(request.info.package));
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_login(claw_pkg_handle_t handle, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && job, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_LOGIN}};
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_logout(claw_pkg_handle_t handle, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && job, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_LOGOUT}};
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_publish(claw_pkg_handle_t handle, claw_pkg_kind_t kind, const char *id, const char *version,
                           const char *notes, uint32_t *job)
{
    ESP_RETURN_ON_FALSE(handle && kind_valid(kind) && claw_pkg_id_is_valid(id) && job, ESP_ERR_INVALID_ARG, TAG,
                        "invalid args");
    ESP_RETURN_ON_FALSE(!version || pkg_version_is_valid(version), ESP_ERR_INVALID_ARG, TAG, "invalid version");
    ESP_RETURN_ON_FALSE(!notes || strlen(notes) <= CLAW_PKG_NOTES_MAX_LEN, ESP_ERR_INVALID_ARG, TAG, "notes too long");
    pkg_job_t request = {.info = {.action = CLAW_PKG_ACTION_PUBLISH, .kind = kind}};
    strlcpy(request.info.package, id, sizeof(request.info.package));
    strlcpy(request.info.version, version ? version : "", sizeof(request.info.version));
    if (notes && notes[0]) {
        request.notes = strdup(notes);
        ESP_RETURN_ON_FALSE(request.notes, ESP_ERR_NO_MEM, TAG, "no memory");
    }
    return submit(handle, &request, job);
}

esp_err_t claw_pkg_set_credential(claw_pkg_handle_t handle, const char *token, const char *account)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return pkg_credential_set(handle, token, account, false);
}

esp_err_t claw_pkg_account(claw_pkg_handle_t handle, claw_pkg_account_t *out)
{
    ESP_RETURN_ON_FALSE(handle && out, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    *out = handle->account;
    xSemaphoreGive(handle->lock);
    return ESP_OK;
}

esp_err_t claw_pkg_cancel(claw_pkg_handle_t handle, uint32_t id)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    esp_err_t err = ESP_OK;
    bool changed = false;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    pkg_job_t *job = find_job(handle, id);
    if (!job) {
        err = ESP_ERR_NOT_FOUND;
    } else if (job->info.state == CLAW_PKG_JOB_QUEUED) {
        job->info.state = CLAW_PKG_JOB_CANCELLED;
        strlcpy(job->info.error_code, CLAW_PKG_ERR_CANCELLED, sizeof(job->info.error_code));
        changed = true;
    } else if (job->info.state == CLAW_PKG_JOB_RUNNING) {
        atomic_store(&job->cancel, true); // The worker observes it at its next transfer or step.
    }
    xSemaphoreGive(handle->lock);
    xSemaphoreGive(handle->wake); // A sign-in waiting for approval reacts at once.
    if (changed) {
        pkg_notify(handle);
    }
    return err;
}

esp_err_t claw_pkg_job(claw_pkg_handle_t handle, uint32_t id, claw_pkg_job_info_t *out)
{
    ESP_RETURN_ON_FALSE(handle && out, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    const pkg_job_t *job = find_job(handle, id);
    if (job) {
        *out = job->info;
    }
    xSemaphoreGive(handle->lock);
    return job ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static int compare_jobs(const void *a, const void *b)
{
    uint32_t left = ((const claw_pkg_job_info_t *)a)->id, right = ((const claw_pkg_job_info_t *)b)->id;
    return left < right ? -1 : left > right;
}

esp_err_t claw_pkg_jobs(claw_pkg_handle_t handle, claw_pkg_job_info_t *out, size_t *count)
{
    ESP_RETURN_ON_FALSE(handle && out && count, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    *count = 0;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    for (size_t i = 0; i < CLAW_PKG_MAX_JOBS; ++i) {
        if (handle->jobs[i].used) {
            out[(*count)++] = handle->jobs[i].info;
        }
    }
    xSemaphoreGive(handle->lock);
    qsort(out, *count, sizeof(*out), compare_jobs);
    return ESP_OK;
}

esp_err_t claw_pkg_icon(claw_pkg_handle_t handle, const char *url, char *path, size_t size)
{
    ESP_RETURN_ON_FALSE(handle && url && path && size, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    size_t prefix = strlen(handle->server_url);
    if (strncmp(url, handle->server_url, prefix) || url[prefix] != '/' || strlen(url) >= PKG_URL_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint32_t key = pkg_icon_key(url);
    esp_err_t err = pkg_icon_find(handle, key, path, size);
    if (err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    bool queued = false;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    pkg_icon_t *slot = NULL, *spare = NULL;
    for (size_t i = 0; i < PKG_ICON_SLOTS && !slot; ++i) {
        pkg_icon_t *icon = &handle->icons[i];
        if (icon->state != PKG_ICON_FREE && icon->key == key) {
            slot = icon;
        } else if (!spare && (icon->state == PKG_ICON_FREE || icon->state == PKG_ICON_FAILED)) {
            spare = icon;
        }
    }
    if (slot) {
        err = slot->state == PKG_ICON_FAILED ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
    } else if (spare && !atomic_load(&handle->stopping)) {
        char *copy = strdup(url);
        if (copy) {
            free(spare->url);
            *spare = (pkg_icon_t) {
                .state = PKG_ICON_QUEUED, .key = key, .url = copy
            };
            queued = true;
        }
    }
    xSemaphoreGive(handle->lock);
    if (queued) {
        xSemaphoreGive(handle->wake);
    }
    return err; // Without a free slot the caller asks again after the next change.
}

esp_err_t claw_pkg_add_listener(claw_pkg_handle_t handle, claw_pkg_listener_t listener, void *ctx)
{
    ESP_RETURN_ON_FALSE(handle && listener, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    pkg_listener_t *item = calloc(1, sizeof(*item));
    ESP_RETURN_ON_FALSE(item, ESP_ERR_NO_MEM, TAG, "no memory for listener");
    item->callback = listener;
    item->ctx = ctx;
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    item->next = handle->listeners;
    handle->listeners = item;
    xSemaphoreGive(handle->listener_lock);
    return ESP_OK;
}

esp_err_t claw_pkg_remove_listener(claw_pkg_handle_t handle, claw_pkg_listener_t listener, void *ctx)
{
    ESP_RETURN_ON_FALSE(handle && listener, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    pkg_listener_t *found = NULL;
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    for (pkg_listener_t **link = &handle->listeners; *link; link = &(*link)->next) {
        if ((*link)->callback == listener && (*link)->ctx == ctx) {
            found = *link;
            *link = found->next;
            break;
        }
    }
    xSemaphoreGive(handle->listener_lock);
    free(found);
    return found ? ESP_OK : ESP_ERR_NOT_FOUND;
}
