/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#define PKG_LOGIN_INTERVAL_S       5
#define PKG_LOGIN_MIN_INTERVAL_S   1
#define PKG_LOGIN_SLOW_DOWN_MS     5000
#define PKG_LOGIN_EXPIRES_S        600
#define PKG_LOGIN_MAX_EXPIRES_S    1800
#define PKG_HTTP_TOO_MANY          429
#define PKG_HTTP_SERVER_ERROR      500
#define PKG_US_PER_MS              1000
#define PKG_US_PER_S               1000000

#define PKG_AUTH_PENDING   "authorization_pending"
#define PKG_AUTH_SLOW_DOWN "slow_down"
#define PKG_AUTH_EXPIRED   "expired_token"
#define PKG_AUTH_DENIED    "access_denied"
#define PKG_AUTH_INVALID   "invalid_grant"

#define PKG_RESULT_LOGGED_IN  "logged_in"
#define PKG_RESULT_LOGGED_OUT "logged_out"

static const char *TAG = "claw_pkg";

/* --- Credential --- */

esp_err_t pkg_credential_init(claw_pkg_handle_t pkg, const claw_pkg_config_t *config)
{
    pkg->client_name = strdup(config->client_name && config->client_name[0] ? config->client_name : "ESP-Claw");
    if (!pkg->client_name) {
        return ESP_ERR_NO_MEM;
    }
    pkg->save_credential = config->save_credential;
    pkg->credential_ctx = config->credential_ctx;
    return pkg_credential_set(pkg, config->token, config->account, false);
}

void pkg_credential_free(claw_pkg_handle_t pkg)
{
    if (pkg->token) {
        pkg_wipe(pkg->token, strlen(pkg->token));
        free(pkg->token);
        pkg->token = NULL;
    }
    pkg_wipe(&pkg->login, sizeof(pkg->login));
    free(pkg->client_name);
    pkg->client_name = NULL;
}

esp_err_t pkg_credential_set(claw_pkg_handle_t pkg, const char *token, const char *account, bool save)
{
    token = token ? token : "";
    account = token[0] && account ? account : "";
    if (strnlen(token, CLAW_PKG_TOKEN_MAX_LEN + 1) > CLAW_PKG_TOKEN_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    char *copy = token[0] ? strdup(token) : NULL;
    if (token[0] && !copy) {
        return ESP_ERR_NO_MEM;
    }
    char old_account[CLAW_PKG_ACCOUNT_SIZE];
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    char *old = pkg->token;
    strlcpy(old_account, pkg->account.account, sizeof(old_account));
    const uint32_t revision = ++pkg->credential_revision;
    pkg->token = copy;
    pkg->account.signed_in = copy != NULL;
    strlcpy(pkg->account.account, account, sizeof(pkg->account.account));
    xSemaphoreGive(pkg->lock);
    esp_err_t err = ESP_OK;
    char *discarded = old;
    if (save && pkg->save_credential) {
        err = pkg->save_credential(pkg->credential_ctx, token, account);
        if (err != ESP_OK) {
            // The settings callback can re-enter and replace the credential, including a NULL token.
            xSemaphoreTake(pkg->lock, portMAX_DELAY);
            if (pkg->credential_revision == revision && pkg->token == copy) {
                discarded = pkg->token;
                pkg->token = old;
                pkg->account.signed_in = old != NULL;
                strlcpy(pkg->account.account, old_account, sizeof(pkg->account.account));
            }
            xSemaphoreGive(pkg->lock);
            ESP_LOGW(TAG, "Save credential failed: %s", esp_err_to_name(err));
        }
    }
    if (discarded) {
        pkg_wipe(discarded, strlen(discarded));
        free(discarded);
        discarded = NULL;
    }
    pkg_notify(pkg);
    return err;
}

bool pkg_token_copy(claw_pkg_handle_t pkg, char out[CLAW_PKG_TOKEN_MAX_LEN + 1])
{
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    bool held = pkg->token != NULL;
    strlcpy(out, held ? pkg->token : "", CLAW_PKG_TOKEN_MAX_LEN + 1);
    xSemaphoreGive(pkg->lock);
    return held;
}

// Copies a secret string of the response and wipes it in place.
static bool take_secret(cJSON *json, const char *key, char *out, size_t size)
{
    char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, key));
    size_t length = text ? strlen(text) : 0;
    bool ok = length && length < size;
    if (ok) {
        memcpy(out, text, length + 1);
    }
    if (text) {
        pkg_wipe(text, length);
    }
    return ok;
}

/* --- Sign-in --- */

static void set_pending_code(claw_pkg_handle_t pkg, const char *user_code, const char *uri)
{
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    strlcpy(pkg->account.user_code, user_code, sizeof(pkg->account.user_code));
    strlcpy(pkg->account.verification_uri, uri, sizeof(pkg->account.verification_uri));
    xSemaphoreGive(pkg->lock);
}

static void reset_login(claw_pkg_handle_t pkg)
{
    pkg_wipe(&pkg->login, sizeof(pkg->login));
    set_pending_code(pkg, "", "");
}

void pkg_run_login(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome, bool *parked)
{
    *parked = false;
    pkg_job_progress(pkg, job, "request", 0, 0);
    cJSON *body = cJSON_CreateObject();
    if (!body || !cJSON_AddStringToObject(body, "client_name", pkg->client_name)) {
        cJSON_Delete(body);
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        return;
    }
    const pkg_api_request_t request = {.method = CLAW_PKG_METHOD_POST, .path = "/api/v1/auth/device", .json = body};
    pkg_api_result_t result;
    esp_err_t err = pkg_api_call(pkg, job, &request, &result);
    cJSON_Delete(body);
    body = NULL;
    if (err != ESP_OK || !pkg_api_ok(&result)) {
        pkg_api_fail(pkg, outcome, err, &result);
        pkg_api_result_free(&result);
        return;
    }
    const char *user_code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result.json, "user_code"));
    const char *uri = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result.json,
                                                                            "verification_uri_complete"));
    uri = uri ? uri : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result.json, "verification_uri"));
    const cJSON *interval = cJSON_GetObjectItemCaseSensitive(result.json, "interval");
    const cJSON *expires = cJSON_GetObjectItemCaseSensitive(result.json, "expires_in");
    pkg_login_t *login = &pkg->login;
    bool ok = take_secret(result.json, "device_code", login->device_code, sizeof(login->device_code)) &&
              user_code && user_code[0] && strlen(user_code) < CLAW_PKG_USER_CODE_SIZE && uri &&
              !strncmp(uri, "http", 4) && strlen(uri) < CLAW_PKG_URI_SIZE;
    if (!ok) {
        pkg_wipe(login, sizeof(*login));
        pkg_api_result_free(&result);
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "invalid response");
        return;
    }
    int interval_s = cJSON_IsNumber(interval) ? (int)interval->valuedouble : PKG_LOGIN_INTERVAL_S;
    int expires_s = cJSON_IsNumber(expires) ? (int)expires->valuedouble : PKG_LOGIN_EXPIRES_S;
    interval_s = interval_s < PKG_LOGIN_MIN_INTERVAL_S ? PKG_LOGIN_MIN_INTERVAL_S : interval_s;
    expires_s = expires_s <= 0 || expires_s > PKG_LOGIN_MAX_EXPIRES_S ? PKG_LOGIN_EXPIRES_S : expires_s;
    const int64_t now = esp_timer_get_time();
    login->job = job;
    login->interval_ms = (uint32_t)interval_s * 1000;
    login->next_poll_us = now + (int64_t)login->interval_ms * PKG_US_PER_MS;
    login->deadline_us = now + (int64_t)expires_s * PKG_US_PER_S;
    set_pending_code(pkg, user_code, uri);
    pkg_api_result_free(&result);
    pkg_job_progress(pkg, job, "authorize", 0, 0);
    *parked = true;
}

bool pkg_login_due(claw_pkg_handle_t pkg, TickType_t *wait)
{
    const pkg_login_t *login = &pkg->login;
    if (!login->job) {
        return false;
    }
    if (pkg_should_stop(pkg, login->job)) {
        return true;
    }
    int64_t remaining_us = login->next_poll_us - esp_timer_get_time();
    if (remaining_us <= 0) {
        return true;
    }
    TickType_t ticks = pdMS_TO_TICKS((remaining_us + PKG_US_PER_MS - 1) / PKG_US_PER_MS);
    ticks = ticks ? ticks : 1;
    *wait = ticks < *wait ? ticks : *wait;
    return false;
}

static void finish_sign_in(claw_pkg_handle_t pkg, pkg_job_t *job, const char *token, pkg_outcome_t *outcome)
{
    pkg_job_progress(pkg, job, "account", 0, 0);
    const pkg_api_request_t request = {.method = CLAW_PKG_METHOD_GET, .path = "/api/v1/me", .token = token};
    pkg_api_result_t result;
    esp_err_t err = pkg_api_call(pkg, job, &request, &result);
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(result.json, "user");
    const char *handle = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(user, "handle"));
    // The token is valid even when the account lookup fails; the handle is cosmetic.
    err = pkg_credential_set(pkg, token, err == ESP_OK && pkg_api_ok(&result) && handle ? handle : "", true);
    pkg_api_result_free(&result);
    if (err == ESP_ERR_NO_MEM) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
    } else if (err != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "%s", esp_err_to_name(err));
    } else {
        outcome->result = PKG_RESULT_LOGGED_IN;
    }
}

// Polls the token endpoint once. Returns true once the sign-in has finished either way.
static bool poll_token(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    pkg_login_t *login = &pkg->login;
    if (pkg_should_stop(pkg, job)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_CANCELLED, "cancelled");
        return true;
    }
    if (esp_timer_get_time() >= login->deadline_us) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_EXPIRED, "sign-in code expired");
        return true;
    }
    cJSON *body = cJSON_CreateObject();
    cJSON *code = body ? cJSON_AddStringToObject(body, "device_code", login->device_code) : NULL;
    if (!code) {
        cJSON_Delete(body);
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        return true;
    }
    const pkg_api_request_t request = {.method = CLAW_PKG_METHOD_POST, .path = "/api/v1/auth/token", .json = body};
    pkg_api_result_t result;
    esp_err_t err = pkg_api_call(pkg, job, &request, &result);
    pkg_wipe(code->valuestring, strlen(code->valuestring));
    cJSON_Delete(body);
    body = NULL;
    bool finished = true;
    char token[CLAW_PKG_TOKEN_MAX_LEN + 1];
    if (err == ESP_OK && pkg_api_ok(&result)) {
        if (take_secret(result.json, "access_token", token, sizeof(token))) {
            finish_sign_in(pkg, job, token, outcome);
        } else {
            pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "invalid response");
        }
        pkg_wipe(token, sizeof(token));
    } else if (err == ESP_OK && !strcmp(result.error, PKG_AUTH_EXPIRED)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_EXPIRED, "sign-in code expired");
    } else if (err == ESP_OK && !strcmp(result.error, PKG_AUTH_INVALID)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_EXPIRED, "sign-in code is no longer valid");
    } else if (err == ESP_OK && !strcmp(result.error, PKG_AUTH_DENIED)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_DENIED, "sign-in declined");
    } else if (err == ESP_OK && result.status < PKG_HTTP_SERVER_ERROR && result.status != PKG_HTTP_TOO_MANY &&
               strcmp(result.error, PKG_AUTH_PENDING) && strcmp(result.error, PKG_AUTH_SLOW_DOWN)) {
        pkg_api_fail(pkg, outcome, err, &result);
    } else if (err == ESP_ERR_NO_MEM || pkg_should_stop(pkg, job)) {
        pkg_api_fail(pkg, outcome, err, &result);
    } else {
        // Pending, throttled, or a transient failure: poll again until the code expires.
        if (!strcmp(result.error, PKG_AUTH_SLOW_DOWN) || result.status == PKG_HTTP_TOO_MANY) {
            login->interval_ms += PKG_LOGIN_SLOW_DOWN_MS;
        }
        login->next_poll_us = esp_timer_get_time() + (int64_t)login->interval_ms * PKG_US_PER_MS;
        finished = false;
    }
    pkg_api_result_free(&result);
    return finished;
}

void pkg_login_step(claw_pkg_handle_t pkg)
{
    pkg_job_t *job = pkg->login.job;
    pkg_outcome_t outcome = {0};
    if (poll_token(pkg, job, &outcome)) {
        reset_login(pkg);
        pkg_finish_job(pkg, job, &outcome);
    }
}

void pkg_login_abort(claw_pkg_handle_t pkg)
{
    reset_login(pkg);
}

/* --- Sign-out --- */

void pkg_run_logout(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    char token[CLAW_PKG_TOKEN_MAX_LEN + 1];
    bool held = pkg_token_copy(pkg, token);
    esp_err_t err = pkg_credential_set(pkg, NULL, NULL, true);
    if (err != ESP_OK) {
        pkg_wipe(token, sizeof(token));
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "%s", esp_err_to_name(err));
        return;
    }
    if (held) {
        // Best effort: the device forgets the token even when the store cannot be reached.
        pkg_job_progress(pkg, job, "revoke", 0, 0);
        const pkg_api_request_t request = {.method = CLAW_PKG_METHOD_POST, .path = "/api/v1/auth/revoke", .token = token};
        pkg_api_result_t result;
        (void)pkg_api_call(pkg, job, &request, &result);
        pkg_api_result_free(&result);
    }
    pkg_wipe(token, sizeof(token));
    outcome->result = PKG_RESULT_LOGGED_OUT;
}
