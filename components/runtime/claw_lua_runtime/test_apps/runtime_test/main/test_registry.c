/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>

#include "claw_lua_module_registry.h"
#include "unity.h"

#define REGISTRY_ORDER_BYTES 128
#define REGISTRY_FAKE_RUNTIME ((claw_lua_runtime_handle_t)1)

static char s_order[REGISTRY_ORDER_BYTES];
static void *s_seen_ctx;

static esp_err_t record(const char *id)
{
    strlcat(s_order, id, sizeof(s_order));
    strlcat(s_order, ";", sizeof(s_order));
    return ESP_OK;
}

static esp_err_t install_alpha(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return record("alpha");
}

static esp_err_t install_beta(claw_lua_runtime_handle_t runtime)
{
    (void)runtime;
    return record("beta");
}

static esp_err_t install_bound(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)runtime;
    s_seen_ctx = ctx;
    return record("bound");
}

static esp_err_t install_failing(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)runtime;
    (void)ctx;
    record("failing");
    return ESP_ERR_NO_MEM;
}

CLAW_LUA_MODULE_DEFINE(alpha_desc, "alpha", install_alpha);
CLAW_LUA_MODULE_DEFINE(beta_desc, "beta", install_beta);
static const claw_lua_module_desc_t bound_desc = {.id = "bound", .install = install_bound};
static const claw_lua_module_desc_t failing_desc = {.id = "failing", .install = install_failing};
static const claw_lua_module_desc_t anonymous_desc = {.id = "", .install = install_bound};

TEST_CASE("registry installs modules once in order and rejects late additions", "[registry]")
{
    claw_lua_module_registry_handle_t registry = NULL;
    int service = 7;
    s_order[0] = '\0';
    s_seen_ctx = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_create(&registry));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_add(registry, &alpha_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_add(registry, &bound_desc, &service));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_add(registry, &beta_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lua_module_registry_add(registry, &alpha_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_module_registry_add(registry, &anonymous_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_module_registry_install(registry, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_install(registry, REGISTRY_FAKE_RUNTIME));
    TEST_ASSERT_EQUAL_STRING("alpha;bound;beta;", s_order);
    TEST_ASSERT_EQUAL_PTR(&service, s_seen_ctx);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lua_module_registry_install(registry, REGISTRY_FAKE_RUNTIME));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lua_module_registry_add(registry, &failing_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_delete(registry));
}

TEST_CASE("registry stops installing at the first failing module", "[registry]")
{
    claw_lua_module_registry_handle_t registry = NULL;
    s_order[0] = '\0';
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_create(&registry));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_add(registry, &failing_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_add(registry, &alpha_desc, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_lua_module_registry_install(registry, REGISTRY_FAKE_RUNTIME));
    TEST_ASSERT_EQUAL_STRING("failing;", s_order);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_module_registry_delete(registry));
}
