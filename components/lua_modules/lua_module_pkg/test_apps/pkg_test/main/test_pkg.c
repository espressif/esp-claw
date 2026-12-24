/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_LINUX
#include <utime.h>
#endif

#include "cJSON.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_pkg.h"
#include "test_pkg_fakes.h"
#include "unity.h"

#define JOB_TIMEOUT_US (5 * 1000 * 1000)
#define JOB_POLL_MS    5
#define STOP_TIMEOUT_MS 5000
#define LEASE_WAIT_MS   50
#define LARGE_FILE_BYTES (20 * 1024)

CLAW_TEST_LUA_EMBEDDED(pkg_basic_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("pkg_basic.lua", pkg_basic_lua),
};

typedef struct {
    fake_server_t server;
    fake_store_t apps;
    fake_store_t skills;
    char data_dir[FAKE_ROOT_BYTES];
    char cache_dir[FAKE_ROOT_BYTES];
    char saved_token[CLAW_PKG_TOKEN_MAX_LEN + 1];
    char saved_account[CLAW_PKG_ACCOUNT_SIZE];
    bool fail_save;
    unsigned saves;
    claw_pkg_handle_t pkg;
} fixture_t;

static fixture_t s_fixture;

void claw_test_case_setup(void)
{
    memset(&s_fixture, 0, sizeof(s_fixture));
    fake_path(s_fixture.apps.root, FAKE_ROOT_BYTES, "apps");
    fake_path(s_fixture.skills.root, FAKE_ROOT_BYTES, "skills");
    fake_path(s_fixture.data_dir, FAKE_ROOT_BYTES, "data/pkg");
    fake_path(s_fixture.cache_dir, FAKE_ROOT_BYTES, "cache/pkg");
}

static void pkg_stop(void)
{
    if (s_fixture.pkg) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_stop(s_fixture.pkg, STOP_TIMEOUT_MS));
        TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_delete(s_fixture.pkg));
        s_fixture.pkg = NULL;
    }
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
    pkg_stop();
    fake_server_clear(&s_fixture.server);
}

static void count_change(void *ctx)
{
    ++*(unsigned *)ctx;
}

static esp_err_t save_credential(void *ctx, const char *token, const char *account)
{
    fixture_t *fixture = ctx;
    if (fixture->fail_save) {
        fixture->fail_save = false;
        return ESP_FAIL;
    }
    esp_err_t err = claw_pkg_set_credential(fixture->pkg, token, account);
    if (err != ESP_OK) {
        return err;
    }
    strlcpy(fixture->saved_token, token, sizeof(fixture->saved_token));
    strlcpy(fixture->saved_account, account, sizeof(fixture->saved_account));
    ++fixture->saves;
    return ESP_OK;
}

static void pkg_start(void)
{
    claw_pkg_config_t config = CLAW_PKG_DEFAULT_CONFIG();
    config.server_url = FAKE_SERVER_URL;
    config.data_dir = s_fixture.data_dir;
    config.cache_dir = s_fixture.cache_dir;
    config.transport = fake_server_transport(&s_fixture.server);
    config.installers[CLAW_PKG_KIND_APP] = fake_store_installer(&s_fixture.apps);
    config.installers[CLAW_PKG_KIND_SKILL] = fake_store_installer(&s_fixture.skills);
    config.client_name = "Test Device";
    config.save_credential = save_credential;
    config.credential_ctx = &s_fixture;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_create(&config, &s_fixture.pkg));
}

static claw_pkg_job_info_t finish(uint32_t job)
{
    claw_pkg_job_info_t info;
    const int64_t deadline = esp_timer_get_time() + JOB_TIMEOUT_US;
    for (;;) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_job(s_fixture.pkg, job, &info));
        if (info.state != CLAW_PKG_JOB_QUEUED && info.state != CLAW_PKG_JOB_RUNNING) {
            return info;
        }
        TEST_ASSERT_TRUE_MESSAGE(esp_timer_get_time() < deadline, "job did not finish");
        vTaskDelay(pdMS_TO_TICKS(JOB_POLL_MS));
    }
}

static claw_pkg_job_info_t install(const char *id, bool replace)
{
    uint32_t job = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_install(s_fixture.pkg, CLAW_PKG_KIND_APP, id, replace, &job));
    return finish(job);
}

static claw_pkg_job_info_t remove_app(const char *id)
{
    uint32_t job = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_remove(s_fixture.pkg, CLAW_PKG_KIND_APP, id, &job));
    return finish(job);
}

static void refresh(void)
{
    const claw_pkg_query_t query = {.kind = CLAW_PKG_KIND_APP};
    uint32_t job = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_refresh(s_fixture.pkg, &query, &job));
    claw_pkg_job_info_t info = finish(job);
    TEST_ASSERT_EQUAL(CLAW_PKG_JOB_DONE, info.state);
    TEST_ASSERT_EQUAL_STRING("refreshed", info.result);
}

static void assert_done(const claw_pkg_job_info_t *info, const char *result)
{
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", info->error_code, info->error_message);
    TEST_ASSERT_EQUAL(CLAW_PKG_JOB_DONE, info->state);
    TEST_ASSERT_EQUAL_STRING(result, info->result);
}

static void assert_failed(const claw_pkg_job_info_t *info, const char *code)
{
    TEST_ASSERT_EQUAL(CLAW_PKG_JOB_FAILED, info->state);
    TEST_ASSERT_EQUAL_STRING(code, info->error_code);
}

// Publishes a version whose main.lua holds text, next to an empty file and a nested script.
static void publish(const char *id, const char *version_id, const char *version, const char *text)
{
    char path[FAKE_PATH_BYTES], relative[FAKE_PATH_BYTES];
    snprintf(relative, sizeof(relative), "src/%s/main.lua", version_id);
    fake_path(path, sizeof(path), relative);
    fake_write_file(path, text);
    snprintf(relative, sizeof(relative), "src/%s/scripts/empty.lua", version_id);
    fake_path(path, sizeof(path), relative);
    fake_write_file(path, "");
    snprintf(relative, sizeof(relative), "src/%s", version_id);
    fake_path(path, sizeof(path), relative);
    fake_server_publish(&s_fixture.server, id, version_id, version, path);
}

static void installed_path(const char *id, char *out)
{
    snprintf(out, FAKE_PATH_BYTES, "%s/%s/main.lua", s_fixture.apps.root, id);
}

static void assert_main(const char *id, const char *expected)
{
    char path[FAKE_PATH_BYTES], text[LARGE_FILE_BYTES + 1];
    installed_path(id, path);
    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    size_t length = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[length] = '\0';
    TEST_ASSERT_EQUAL_STRING(expected, text);
}

static bool app_exists(const char *id)
{
    char path[FAKE_PATH_BYTES];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", s_fixture.apps.root, id);
    return stat(path, &st) == 0;
}

static void assert_state(const char *id, const char *expected)
{
    const claw_pkg_query_t query = {.kind = CLAW_PKG_KIND_APP};
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_catalog(s_fixture.pkg, &query, &json));
    cJSON *page = cJSON_Parse(json);
    free(json);
    const cJSON *item, *found = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(page, "items")) {
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "id")), id)) {
            found = item;
        }
    }
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_EQUAL_STRING(expected, cJSON_GetStringValue(cJSON_GetObjectItem(found, "state")));
    cJSON_Delete(page);
}

static cJSON *installed_list(void)
{
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_installed(s_fixture.pkg, CLAW_PKG_KIND_APP, &json));
    cJSON *list = cJSON_Parse(json);
    free(json);
    TEST_ASSERT_TRUE(cJSON_IsArray(list));
    return list;
}

static size_t count_entries(const char *directory)
{
    DIR *dir = opendir(directory);
    TEST_ASSERT_NOT_NULL_MESSAGE(dir, directory);
    size_t count = 0;
    for (struct dirent * item; (item = readdir(dir));) {
        count += strcmp(item->d_name, ".") && strcmp(item->d_name, "..");
    }
    TEST_ASSERT_EQUAL(0, closedir(dir));
    return count;
}

TEST_CASE("pkg startup clears interrupted downloads and leaves clean staging untouched", "[pkg]")
{
    char staging[FAKE_PATH_BYTES], path[FAKE_PATH_BYTES];
    snprintf(staging, sizeof(staging), "%s/staging", s_fixture.cache_dir);
    snprintf(path, sizeof(path), "%s/staging/1/scripts/main.lua", s_fixture.cache_dir);
    fake_write_file(path, "partial");
    snprintf(path, sizeof(path), "%s/staging/2/bundle", s_fixture.cache_dir);
    fake_write_file(path, "partial");
    snprintf(path, sizeof(path), "%s/icons/keep", s_fixture.cache_dir);
    fake_write_file(path, "cached");
    pkg_start();
    TEST_ASSERT_EQUAL(0, count_entries(staging));
    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(path, &st));
    pkg_stop();

#if CONFIG_IDF_TARGET_LINUX
    // A fixed timestamp detects directory replacements even if the filesystem recycles the inode.
    const struct utimbuf stamp = {.actime = 1, .modtime = 1};
    TEST_ASSERT_EQUAL(0, utime(staging, &stamp));
    pkg_start();
    TEST_ASSERT_EQUAL(0, stat(staging, &st));
    TEST_ASSERT_EQUAL(stamp.modtime, st.st_mtime);
#endif
}

TEST_CASE("pkg installs, updates and removes store packages", "[pkg]")
{
    publish("demo", "v1", "1.0.0", "return 1\n");
    pkg_start();
    const claw_pkg_query_t query = {.kind = CLAW_PKG_KIND_APP};
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_pkg_catalog(s_fixture.pkg, &query, &json));
    refresh();
    assert_state("demo", "available");

    claw_pkg_job_info_t info = install("demo", false);
    assert_done(&info, "installed");
    assert_main("demo", "return 1\n");
    assert_state("demo", "installed");
    info = install("demo", false);
    assert_done(&info, "up_to_date");

    publish("demo", "v2", "1.1.0", "return 2\n");
    refresh();
    assert_state("demo", "update");
    cJSON *list = installed_list();
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(list, 0), "update")));
    cJSON_Delete(list);
    info = install("demo", false);
    assert_done(&info, "updated");
    assert_main("demo", "return 2\n");

    // Receipts survive a restart of the service.
    pkg_stop();
    pkg_start();
    list = installed_list();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(list));
    const cJSON *entry = cJSON_GetArrayItem(list, 0);
    TEST_ASSERT_EQUAL_STRING("demo", cJSON_GetStringValue(cJSON_GetObjectItem(entry, "id")));
    TEST_ASSERT_EQUAL_STRING("1.1.0", cJSON_GetStringValue(cJSON_GetObjectItem(entry, "version")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(entry, "update")));
    cJSON_Delete(list);

    info = remove_app("demo");
    assert_done(&info, "removed");
    TEST_ASSERT_FALSE(app_exists("demo"));
    assert_state("demo", "available");
    info = remove_app("demo");
    assert_failed(&info, CLAW_PKG_ERR_NOT_INSTALLED);
    list = installed_list();
    TEST_ASSERT_EQUAL(0, cJSON_GetArraySize(list));
    cJSON_Delete(list);

    // Stop drains leases like other services; a registered listener keeps the manager alive.
    claw_service_ref_handle_t ref = claw_pkg_get_ref(s_fixture.pkg);
    unsigned changes = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_add_listener(s_fixture.pkg, count_change, &changes));
    TEST_ASSERT_NOT_NULL(claw_service_ref_acquire(ref));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_pkg_stop(s_fixture.pkg, LEASE_WAIT_MS));
    claw_service_ref_release(ref);
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_stop(s_fixture.pkg, STOP_TIMEOUT_MS));
    TEST_ASSERT_GREATER_THAN(0, changes);
    TEST_ASSERT_NULL(claw_service_ref_acquire(ref));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_pkg_delete(s_fixture.pkg));
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_remove_listener(s_fixture.pkg, count_change, &changes));
}

TEST_CASE("pkg resumes interrupted downloads and rejects damaged bundles", "[pkg]")
{
    char *large = malloc(LARGE_FILE_BYTES + 1);
    TEST_ASSERT_NOT_NULL(large);
    for (size_t i = 0; i < LARGE_FILE_BYTES; ++i) {
        large[i] = (char)('a' + i % 26);
    }
    large[LARGE_FILE_BYTES] = '\0';
    publish("demo", "v1", "1.0.0", large);
    pkg_start();

    s_fixture.server.drop_after = LARGE_FILE_BYTES / 3;
    claw_pkg_job_info_t info = install("demo", false);
    assert_done(&info, "installed");
    assert_main("demo", large);
    TEST_ASSERT_EQUAL(2, s_fixture.server.bundle_requests);
    TEST_ASSERT_EQUAL(1, s_fixture.server.ranged_requests);

    // A server that ignores Range resends from the start; the already received prefix is skipped.
    assert_done((info = remove_app("demo"), &info), "removed");
    s_fixture.server.drop_after = LARGE_FILE_BYTES / 2;
    s_fixture.server.ignore_range = true;
    info = install("demo", false);
    assert_done(&info, "installed");
    assert_main("demo", large);
    free(large);

    assert_done((info = remove_app("demo"), &info), "removed");
    s_fixture.server.corrupt = true;
    info = install("demo", false);
    assert_failed(&info, CLAW_PKG_ERR_BAD_BUNDLE);
    TEST_ASSERT_FALSE(app_exists("demo"));
    char staging[FAKE_PATH_BYTES];
    snprintf(staging, sizeof(staging), "%s/staging", s_fixture.cache_dir);
    TEST_ASSERT_EQUAL(0, count_entries(staging));

    info = install("missing", false);
    assert_failed(&info, CLAW_PKG_ERR_NOT_FOUND);
}

TEST_CASE("pkg protects builtin and locally changed packages", "[pkg]")
{
    publish("demo", "v1", "1.0.0", "return 1\n");
    publish(FAKE_BUILTIN_ID, "b1", "1.0.0", "return 0\n");
    pkg_start();
    claw_pkg_job_info_t info = install(FAKE_BUILTIN_ID, false);
    assert_failed(&info, CLAW_PKG_ERR_BUILTIN);
    info = remove_app(FAKE_BUILTIN_ID);
    assert_failed(&info, CLAW_PKG_ERR_BUILTIN);

    // A same-named package that did not come from the store is only replaced on request.
    char path[FAKE_PATH_BYTES];
    installed_path("demo", path);
    fake_write_file(path, "local\n");
    refresh();
    assert_state("demo", "local");
    info = install("demo", false);
    assert_failed(&info, CLAW_PKG_ERR_LOCAL);
    assert_main("demo", "local\n");
    info = install("demo", true);
    assert_done(&info, "updated");
    assert_main("demo", "return 1\n");

    fake_write_file(path, "edited\n");
    publish("demo", "v2", "1.1.0", "return 2\n");
    info = install("demo", false);
    assert_failed(&info, CLAW_PKG_ERR_LOCAL);
    assert_main("demo", "edited\n");

    s_fixture.apps.busy = true;
    info = install("demo", true);
    assert_failed(&info, CLAW_PKG_ERR_BUSY);
    info = remove_app("demo");
    assert_failed(&info, CLAW_PKG_ERR_BUSY);
    TEST_ASSERT_TRUE(app_exists("demo"));
}

static void write_journal(const char *id, const char *revision, const char *version_id)
{
    char path[FAKE_PATH_BYTES], text[FAKE_PATH_BYTES * 2];
    snprintf(path, sizeof(path), "%s/journal.json", s_fixture.data_dir);
    snprintf(text, sizeof(text),
             "{\"kind\":\"app\",\"id\":\"%s\",\"revision\":\"%s\",\"receipt\":{\"version_id\":\"%s\","
             "\"version\":\"1.0.0\",\"project_id\":\"p\",\"revision\":\"%s\"}}", id, revision, version_id, revision);
    fake_write_file(path, text);
}

TEST_CASE("pkg settles an interrupted commit from its journal", "[pkg]")
{
    char path[FAKE_PATH_BYTES], revision[CLAW_PKG_REVISION_SIZE];
    char journal[FAKE_PATH_BYTES];
    snprintf(journal, sizeof(journal), "%s/journal.json", s_fixture.data_dir);
    struct stat st;
    installed_path("landed", path);
    fake_write_file(path, "return 1\n");
    snprintf(path, sizeof(path), "%s/landed", s_fixture.apps.root);
    TEST_ASSERT_EQUAL(ESP_OK, fake_dir_revision(path, revision));
    write_journal("landed", revision, "v1");

    // Block a receipt write and retry after removing the obstruction.
    char temp[FAKE_PATH_BYTES];
    snprintf(temp, sizeof(temp), "%s/installed.json.tmp", s_fixture.data_dir);
    snprintf(path, sizeof(path), "%s/installed.json.tmp/block", s_fixture.data_dir);
    fake_write_file(path, "block\n");
    pkg_start();
    TEST_ASSERT_EQUAL(0, stat(journal, &st));
    TEST_ASSERT_EQUAL(1, s_fixture.apps.recovers);
    pkg_stop();
    TEST_ASSERT_EQUAL(0, unlink(path));
    TEST_ASSERT_EQUAL(0, rmdir(temp));

    pkg_start();
    TEST_ASSERT_EQUAL(2, s_fixture.apps.recovers);
    TEST_ASSERT_NOT_EQUAL(0, stat(journal, &st));
    cJSON *list = installed_list();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(list));
    TEST_ASSERT_EQUAL_STRING("landed", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(list, 0), "id")));
    cJSON_Delete(list);
    pkg_stop();

    // A commit that never reached the target leaves no receipt behind.
    installed_path("lost", path);
    fake_write_file(path, "old\n");
    write_journal("lost", "00000000", "v1");
    pkg_start();
    TEST_ASSERT_EQUAL(3, s_fixture.apps.recovers);
    list = installed_list();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(list));
    cJSON_Delete(list);
    TEST_ASSERT_NOT_EQUAL(0, stat(journal, &st));
    pkg_stop();

    // An interrupted update left the old tree in its backup and never installed the new revision.
    char backup[FAKE_PATH_BYTES];
    snprintf(path, sizeof(path), "%s/landed", s_fixture.apps.root);
    snprintf(backup, sizeof(backup), "%s/.landed.previous", s_fixture.apps.root);
    TEST_ASSERT_EQUAL(0, rename(path, backup));
    write_journal("landed", "00000000", "v2");
    s_fixture.apps.fail_recover = true;
    pkg_start();
    TEST_ASSERT_FALSE(app_exists("landed"));
    TEST_ASSERT_EQUAL(0, stat(journal, &st));
    list = installed_list();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(list));
    TEST_ASSERT_EQUAL_STRING("v1", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(list, 0), "version_id")));
    cJSON_Delete(list);
    pkg_stop();

    // Stale staging trees left by a crash are cleared without dropping the staging directory itself.
    char stale[FAKE_PATH_BYTES];
    snprintf(stale, sizeof(stale), "%s/staging/leftover/tmp.txt", s_fixture.cache_dir);
    fake_write_file(stale, "stale\n");
    s_fixture.apps.fail_recover = false;
    pkg_start();
    snprintf(stale, sizeof(stale), "%s/staging", s_fixture.cache_dir);
    TEST_ASSERT_EQUAL(0, stat(stale, &st));
    TEST_ASSERT_TRUE(S_ISDIR(st.st_mode));
    TEST_ASSERT_EQUAL(0, count_entries(stale));
    TEST_ASSERT_TRUE(app_exists("landed"));
    TEST_ASSERT_NOT_EQUAL(0, stat(backup, &st));
    TEST_ASSERT_NOT_EQUAL(0, stat(journal, &st));
    list = installed_list();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(list));
    TEST_ASSERT_EQUAL_STRING("v1", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(list, 0), "version_id")));
    cJSON_Delete(list);
}

static claw_pkg_account_t account(void)
{
    claw_pkg_account_t out;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_account(s_fixture.pkg, &out));
    return out;
}

// Starts a sign-in and waits until its code is shown.
static uint32_t start_login(const char *answers)
{
    s_fixture.server.auth_answers = answers;
    s_fixture.server.auth_polls = 0;
    uint32_t job = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_login(s_fixture.pkg, &job));
    const int64_t deadline = esp_timer_get_time() + JOB_TIMEOUT_US;
    while (!account().user_code[0]) {
        TEST_ASSERT_TRUE_MESSAGE(esp_timer_get_time() < deadline, "no sign-in code");
        vTaskDelay(pdMS_TO_TICKS(JOB_POLL_MS));
    }
    return job;
}

static claw_pkg_job_info_t publish_app(const char *id, const char *version, const char *notes)
{
    uint32_t job = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_publish(s_fixture.pkg, CLAW_PKG_KIND_APP, id, version, notes, &job));
    return finish(job);
}

static const char *local_source(const char *id)
{
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_local(s_fixture.pkg, CLAW_PKG_KIND_APP, &json));
    cJSON *list = cJSON_Parse(json);
    free(json);
    const char *source = NULL;
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(item, "id")), id)) {
            const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(item, "source"));
            source = !strcmp(text, "store") ? "store" : "local";
        }
    }
    cJSON_Delete(list);
    return source;
}

TEST_CASE("pkg signs in with a device code and publishes local packages", "[pkg]")
{
    publish("demo", "v1", "1.0.0", "return 1\n");
    pkg_start();
    claw_pkg_job_info_t info = publish_app("demo", NULL, NULL);
    assert_failed(&info, CLAW_PKG_ERR_UNAUTHORIZED);

    uint32_t login = start_login("PA");
    claw_pkg_account_t state = account();
    TEST_ASSERT_EQUAL_STRING(FAKE_USER_CODE, state.user_code);
    TEST_ASSERT_NOT_NULL(strstr(state.verification_uri, "code=" FAKE_USER_CODE));
    TEST_ASSERT_FALSE(state.signed_in);
    uint32_t second = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_pkg_login(s_fixture.pkg, &second));
    // Other jobs keep running while the sign-in waits for approval.
    info = install("demo", false);
    assert_done(&info, "installed");
    info = finish(login);
    assert_done(&info, "logged_in");
    state = account();
    TEST_ASSERT_TRUE(state.signed_in);
    TEST_ASSERT_EQUAL_STRING(FAKE_ACCOUNT, state.account);
    TEST_ASSERT_EQUAL_STRING("", state.user_code);
    TEST_ASSERT_EQUAL_STRING(FAKE_TOKEN, s_fixture.saved_token);
    TEST_ASSERT_EQUAL_STRING(FAKE_ACCOUNT, s_fixture.saved_account);

    char path[FAKE_PATH_BYTES];
    installed_path("Mine", path);
    fake_write_file(path, "return 'mine'\n");
    TEST_ASSERT_EQUAL_STRING("store", local_source("demo"));
    TEST_ASSERT_EQUAL_STRING("local", local_source("Mine"));

    info = publish_app("Mine", NULL, "first");
    assert_done(&info, "submitted");
    TEST_ASSERT_EQUAL_STRING("1.0.0", info.version);
    TEST_ASSERT_EQUAL_STRING("mine", s_fixture.server.projects[0].slug);
    TEST_ASSERT_EQUAL_STRING("first", s_fixture.server.versions[0].notes);
    TEST_ASSERT_TRUE(s_fixture.server.versions[0].submitted);
    uint8_t *expected = NULL;
    size_t expected_size = 0;
    snprintf(path, sizeof(path), "%s/Mine", s_fixture.apps.root);
    fake_pack(path, &expected, &expected_size);
    TEST_ASSERT_EQUAL(expected_size, s_fixture.server.uploaded_size);
    TEST_ASSERT_EQUAL_MEMORY(expected, s_fixture.server.uploaded, expected_size);
    free(expected);

    // A busy upload slot is retried; the next version reuses the project.
    s_fixture.server.upload_busy = 1;
    info = publish_app("Mine", NULL, NULL);
    assert_done(&info, "submitted");
    TEST_ASSERT_EQUAL_STRING("1.0.1", info.version);
    TEST_ASSERT_EQUAL(1, s_fixture.server.project_count);
    TEST_ASSERT_EQUAL(3, s_fixture.server.upload_requests);

    // A lost upload response is settled through the upload session.
    s_fixture.server.lose_upload_response = true;
    s_fixture.server.review_limit = true;
    info = publish_app("Mine", "2.0.0-beta.1", NULL);
    assert_done(&info, "uploaded");
    TEST_ASSERT_EQUAL_STRING("2.0.0-beta.1", info.version);
    info = publish_app("Mine", "2.0.0-beta.1", NULL);
    assert_failed(&info, CLAW_PKG_ERR_REJECTED);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_pkg_publish(s_fixture.pkg, CLAW_PKG_KIND_APP, "Mine", "v1.0.0", NULL,
                                                            &second));
    info = publish_app(FAKE_BUILTIN_ID, NULL, NULL);
    assert_failed(&info, CLAW_PKG_ERR_BUILTIN);

    uint32_t job = 0;
    s_fixture.fail_save = true;
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_logout(s_fixture.pkg, &job));
    info = finish(job);
    assert_failed(&info, CLAW_PKG_ERR_STORAGE);
    TEST_ASSERT_EQUAL_STRING(esp_err_to_name(ESP_FAIL), info.error_message);
    TEST_ASSERT_NULL(info.result);
    TEST_ASSERT_FALSE(s_fixture.server.revoked);
    state = account();
    TEST_ASSERT_TRUE(state.signed_in);
    TEST_ASSERT_EQUAL_STRING(FAKE_ACCOUNT, state.account);
    TEST_ASSERT_EQUAL_STRING(FAKE_TOKEN, s_fixture.saved_token);
    TEST_ASSERT_EQUAL_STRING(FAKE_ACCOUNT, s_fixture.saved_account);

    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_logout(s_fixture.pkg, &job));
    info = finish(job);
    assert_done(&info, "logged_out");
    TEST_ASSERT_TRUE(s_fixture.server.revoked);
    TEST_ASSERT_FALSE(account().signed_in);
    TEST_ASSERT_EQUAL_STRING("", s_fixture.saved_token);
}

TEST_CASE("pkg sign-in handles denial, expiry, cancellation and stale tokens", "[pkg]")
{
    pkg_start();
    claw_pkg_job_info_t info = finish(start_login("D"));
    assert_failed(&info, CLAW_PKG_ERR_DENIED);
    TEST_ASSERT_EQUAL_STRING("", account().user_code);
    info = finish(start_login("E"));
    assert_failed(&info, CLAW_PKG_ERR_EXPIRED);

    uint32_t job = start_login("P");
    const int64_t started = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_cancel(s_fixture.pkg, job));
    info = finish(job);
    TEST_ASSERT_EQUAL(CLAW_PKG_JOB_CANCELLED, info.state);
    TEST_ASSERT_LESS_THAN(500 * 1000, esp_timer_get_time() - started);
    TEST_ASSERT_EQUAL_STRING("", account().user_code);
    TEST_ASSERT_EQUAL(0, s_fixture.saves);

    s_fixture.fail_save = true;
    info = finish(start_login("A"));
    assert_failed(&info, CLAW_PKG_ERR_STORAGE);
    TEST_ASSERT_FALSE(account().signed_in);

    // A token the store rejects is forgotten.
    char path[FAKE_PATH_BYTES];
    installed_path("mine", path);
    fake_write_file(path, "return 1\n");
    TEST_ASSERT_EQUAL(ESP_OK, claw_pkg_set_credential(s_fixture.pkg, "stale", "old"));
    TEST_ASSERT_TRUE(account().signed_in);
    info = publish_app("mine", NULL, NULL);
    assert_failed(&info, CLAW_PKG_ERR_UNAUTHORIZED);
    TEST_ASSERT_FALSE(account().signed_in);
    TEST_ASSERT_EQUAL(1, s_fixture.saves);
    TEST_ASSERT_EQUAL_STRING("", s_fixture.saved_token);

    // A sign-in still waiting when the service stops is cancelled.
    job = start_login("P");
    pkg_stop();
}

static esp_err_t install_lua(claw_lua_runtime_handle_t runtime, void *ctx)
{
    return lua_module_pkg_register(runtime, ctx);
}

TEST_CASE("pkg Lua module drives jobs, watchers and icons", "[pkg]")
{
    publish("demo", "v1", "1.0.0", "return 1\n");
    pkg_start();
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install_lua,
        .install_ctx = claw_pkg_get_ref(s_fixture.pkg),
    };
    claw_test_lua_begin(&config);
    claw_test_lua_expect_file("pkg_basic.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_FALSE(app_exists("demo"));
}
