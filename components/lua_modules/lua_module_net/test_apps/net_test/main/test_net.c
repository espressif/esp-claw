/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "lua_module_net.h"
#include "lwip/sockets.h"
#include "unity.h"

// lwIP's loopback interface answers DNS literals, pings and TCP handshakes without any network.
#define NET_TEST_HOST        "127.0.0.1"
#define NET_PING_COUNT       2
#define NET_PING_INTERVAL_MS 100
#define NET_PING_TIMEOUT_MS  500
#define NET_ARGS_BYTES       192

CLAW_TEST_LUA_EMBEDDED(net_loopback_lua);
CLAW_TEST_LUA_EMBEDDED(net_diagnose_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("net_loopback.lua", net_loopback_lua),
    CLAW_TEST_LUA_SCRIPT("net_diagnose.lua", net_diagnose_lua),
};

// Loopback TCP ports for tcp_probe: a listening socket completes handshakes without accept(), a bound one resets them.
typedef struct {
    int listener;
    int bound;
    unsigned open_port;
    unsigned closed_port;
} net_test_ports_t;

static net_test_ports_t s_ports = {.listener = -1, .bound = -1};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_net_register(runtime);
}

static int open_loopback_port(bool listening, unsigned *port)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(fd >= 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t length = sizeof(address);
    bool ready = bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0 && (!listening || listen(fd, 1) == 0) &&
                 getsockname(fd, (struct sockaddr *)&address, &length) == 0;
    if (!ready) {
        close(fd);
    }
    TEST_ASSERT(ready);
    *port = ntohs(address.sin_port);
    return fd;
}

void claw_test_case_setup(void)
{
    esp_err_t err = esp_netif_init();
    TEST_ASSERT(err == ESP_OK || err == ESP_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    s_ports.listener = open_loopback_port(true, &s_ports.open_port);
    s_ports.bound = open_loopback_port(false, &s_ports.closed_port);
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    if (s_ports.bound >= 0) {
        close(s_ports.bound);
        s_ports.bound = -1;
    }
    if (s_ports.listener >= 0) {
        close(s_ports.listener);
        s_ports.listener = -1;
    }
    esp_event_loop_delete_default();
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

TEST_CASE("net resolves, pings and probes the loopback address", "[net]")
{
    char args[NET_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"host\":\"" NET_TEST_HOST "\",\"count\":%d,\"interval_ms\":%d,\"timeout_ms\":%d,\"open_port\":%u,\"closed_port\":%u}",
                         NET_PING_COUNT, NET_PING_INTERVAL_MS, NET_PING_TIMEOUT_MS, s_ports.open_port, s_ports.closed_port) < (int)sizeof(args));
    claw_test_lua_expect_file("net_loopback.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("net_diagnose example reports each step against the loopback address", "[net][example]")
{
    char args[NET_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"host\":\"" NET_TEST_HOST "\",\"port\":%u,\"count\":%d}", s_ports.open_port, NET_PING_COUNT) < (int)sizeof(args));
    claw_test_lua_expect_file("net_diagnose.lua", args, CLAW_LUA_JOB_DONE, "\"loss_percent\":0");
}
