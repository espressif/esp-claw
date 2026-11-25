/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_module_registry.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char s_order[128];
static void *s_seen_ctx;

static esp_err_t record(const char *id)
{
    strcat(s_order, id);
    strcat(s_order, ";");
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

int main(void)
{
    claw_lua_module_registry_handle_t registry = NULL;
    int service = 7;
    assert(claw_lua_module_registry_create(&registry) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &alpha_desc, NULL) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &bound_desc, &service) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &beta_desc, NULL) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &alpha_desc, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_lua_module_registry_add(registry, &anonymous_desc, NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_lua_module_registry_install(registry, NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_lua_module_registry_install(registry, (claw_lua_runtime_handle_t)1) == ESP_OK);
    assert(strcmp(s_order, "alpha;bound;beta;") == 0 && s_seen_ctx == &service);
    assert(claw_lua_module_registry_install(registry, (claw_lua_runtime_handle_t)1) == ESP_ERR_INVALID_STATE);
    assert(claw_lua_module_registry_add(registry, &failing_desc, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_lua_module_registry_delete(registry) == ESP_OK);

    assert(claw_lua_module_registry_create(&registry) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &failing_desc, NULL) == ESP_OK);
    assert(claw_lua_module_registry_add(registry, &alpha_desc, NULL) == ESP_OK);
    s_order[0] = '\0';
    assert(claw_lua_module_registry_install(registry, (claw_lua_runtime_handle_t)1) == ESP_ERR_NO_MEM);
    assert(strcmp(s_order, "failing;") == 0);
    assert(claw_lua_module_registry_delete(registry) == ESP_OK);
    puts("Lua module registry tests passed");
    return 0;
}
