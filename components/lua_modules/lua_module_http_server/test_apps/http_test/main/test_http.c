/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "lua_module_http.h"
#include "lua_module_http_server.h"
#include "lua_module_json.h"
#include "lua_module_storage.h"
#include "lua_module_system.h"
#include "lua_module_time.h"
#include "unity.h"

// The client reaches the server through lwIP's loopback interface, so no network is needed.
#define HTTP_TEST_HOST       "127.0.0.1"
#define HTTP_TEST_PORT       8080
#define HTTP_TEST_APP        "t"
#define HTTP_STATIC_DIR      "www"
#define HTTP_PAGE_NAME       "index.html"
#define HTTP_PAGE_BODY       "<p>claw</p>"
#define HTTP_POLLS           50
#define HTTP_POLL_MS         100
#define HTTP_TIMEOUT_MS      2000
#define HTTP_PATH_BYTES      256
#define HTTP_ARGS_BYTES      320
#define HTTP_DIR_MODE        0775
#define HTTP_PANEL_APP       "panel"

CLAW_TEST_LUA_EMBEDDED(http_app_lua);
CLAW_TEST_LUA_EMBEDDED(http_client_lua);
CLAW_TEST_LUA_EMBEDDED(http_server_panel_lua);
CLAW_TEST_LUA_EMBEDDED(http_json_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("http_app.lua", http_app_lua),
    CLAW_TEST_LUA_SCRIPT("http_client.lua", http_client_lua),
    CLAW_TEST_LUA_SCRIPT("http_server_panel.lua", http_server_panel_lua),
    CLAW_TEST_LUA_SCRIPT("http_json.lua", http_json_lua),
};

// Owned by the Unity task: started in setup, stopped in teardown.
static httpd_handle_t s_server;

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    lua_http_module_handle_t http = NULL;
    esp_err_t err = lua_module_http_register(runtime, HTTP_TEST_HOST, &http);
    if (err == ESP_OK) {
        err = lua_module_http_server_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_json_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_storage_register(runtime, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_system_register(runtime, NULL);
    }
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

static void start_server(void)
{
    esp_err_t err = esp_netif_init();
    TEST_ASSERT(err == ESP_OK || err == ESP_ERR_INVALID_STATE);
    // The HTTP client and server post their events to the default loop.
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = HTTP_TEST_PORT;
    config.uri_match_fn = httpd_uri_match_wildcard;
    TEST_ASSERT_EQUAL(ESP_OK, httpd_start(&s_server, &config));
    // Same routes the edge_agent HTTP server exposes for Lua apps.
    static const httpd_uri_t routes[] = {
        {.uri = "/lua/*", .method = HTTP_GET, .handler = lua_module_http_server_handle_static},
        {.uri = "/api/lua/*", .method = HTTP_GET, .handler = lua_module_http_server_handle_api},
        {.uri = "/api/lua/*", .method = HTTP_POST, .handler = lua_module_http_server_handle_api},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, httpd_register_uri_handler(s_server, &routes[i]));
    }
}

static void write_page(char *dir, size_t size)
{
    TEST_ASSERT(snprintf(dir, size, "%s/" HTTP_STATIC_DIR, claw_test_runner_root()) < (int)size);
    TEST_ASSERT(mkdir(dir, HTTP_DIR_MODE) == 0 || errno == EEXIST);
    char path[HTTP_PATH_BYTES];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/" HTTP_PAGE_NAME, dir) < (int)sizeof(path));
    FILE *file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    TEST_ASSERT(fputs(HTTP_PAGE_BODY, file) >= 0);
    TEST_ASSERT_EQUAL(0, fclose(file));
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
    start_server();
}

void claw_test_case_teardown(void)
{
    // Stop accepting requests before the runtime that owns the Lua apps goes away.
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
        esp_event_loop_delete_default();
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("http client talks to a Lua http_server app over loopback", "[http]")
{
    char dir[HTTP_PATH_BYTES];
    write_page(dir, sizeof(dir));
    char args[HTTP_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args),
                         "{\"app\":\"" HTTP_TEST_APP "\",\"static_dir\":\"%s\",\"base\":\"http://" HTTP_TEST_HOST ":%d\",\"page_name\":\"" HTTP_PAGE_NAME
                         "\",\"page\":\"" HTTP_PAGE_BODY "\",\"polls\":%d,\"poll_ms\":%d,\"timeout_ms\":%d}",
                         dir, HTTP_TEST_PORT, HTTP_POLLS, HTTP_POLL_MS, HTTP_TIMEOUT_MS) < (int)sizeof(args));
    claw_lua_job_id_t server_job;
    char path[HTTP_PATH_BYTES];
    claw_test_lua_path("http_app.lua", path, sizeof(path));
    const claw_lua_request_t server_request = {.path = path, .args_json = args};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(claw_test_lua_runtime(), &server_request, claw_test_lua_context(), server_job));
    claw_test_lua_expect_file("http_client.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("http_json example calls the http_server_panel example over loopback", "[http][example]")
{
    char dir[HTTP_PATH_BYTES], path[HTTP_PATH_BYTES], args[HTTP_ARGS_BYTES];
    write_page(dir, sizeof(dir));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"web_root\":\"%s\"}", dir) < (int)sizeof(args));
    claw_test_lua_path("http_server_panel.lua", path, sizeof(path));
    const claw_lua_request_t server_request = {.path = path, .args_json = args};
    claw_lua_job_id_t server_job;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(claw_test_lua_runtime(), &server_request, claw_test_lua_context(), server_job));

    char api[HTTP_PATH_BYTES];
    TEST_ASSERT(snprintf(api, sizeof(api), "http://" HTTP_TEST_HOST ":%d/api/lua/" HTTP_PANEL_APP, HTTP_TEST_PORT) < (int)sizeof(api));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"url\":\"%s/state\",\"polls\":%d,\"poll_ms\":%d}", api, HTTP_POLLS, HTTP_POLL_MS) < (int)sizeof(args));
    // The server job registers its routes asynchronously.
    claw_test_lua_expect_code("local http, time = require('http'), require('time')\n"
                              "for _ = 1, args.polls do\n"
                              "    local res = http.request({url = args.url})\n"
                              "    if res and res.status == 200 then return true end\n"
                              "    time.sleep_ms(args.poll_ms)\n"
                              "end\n"
                              "error('panel never became ready')", args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"url\":\"%s/state?room=lab\"}", api) < (int)sizeof(args));
    claw_test_lua_expect_file("http_json.lua", args, CLAW_LUA_JOB_DONE, "\"room\":\"lab\"");
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"url\":\"%s/echo\",\"method\":\"POST\",\"body\":{\"x\":1}}", api) < (int)sizeof(args));
    claw_test_lua_expect_file("http_json.lua", args, CLAW_LUA_JOB_DONE, "application/json");
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"url\":\"%s/missing\"}", api) < (int)sizeof(args));
    // A returned nil, err fails the job and keeps err as its structured error.
    claw_test_lua_expect_file("http_json.lua", args, CLAW_LUA_JOB_FAILED, "\"code\":\"http_status\"");
}
