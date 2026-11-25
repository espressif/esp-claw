/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Host-only validation: reuse the firmware parsers, never start a service or VM.
#include "../../components/lua_modules/lua_module_router/src/router_rules.c"
#include "../../components/lua_modules/lua_module_scheduler/src/claw_scheduler_store.c"
#include "lua.h"
#include "lauxlib.h"
int main(int argc, char **argv)
{
    if (argc != 3) {
        return 2;
    }
    if (!strcmp(argv[1], "lua")) {
        lua_State *state = luaL_newstate();
        if (!state) {
            return 2;
        }
        int status = luaL_loadfile(state, argv[2]);
        if (status) {
            fprintf(stderr, "%s\n", lua_tostring(state, -1));
        }
        lua_close(state);
        return status ? 1 : 0;
    }
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (!strcmp(argv[1], "router")) {
        struct claw_event_router_t *router = calloc(1, sizeof(*router));
        if (!router) {
            return 2;
        }
        router->config.max_rules = 32;
        router->config.max_actions_per_rule = 8;
        router->config.max_document_bytes = 128 * 1024;
        cJSON *root = NULL;
        err = read_rules(router, argv[2], &root);
        cJSON_Delete(root);
        free(router);
    } else if (!strcmp(argv[1], "scheduler")) {
        claw_scheduler_item_t *items = calloc(32, sizeof(*items));
        if (!items) {
            return 2;
        }
        size_t count = 0;
        err = claw_scheduler_load_items(argv[2], items, 32, &count);
        free(items);
    }
    if (err != ESP_OK) {
        fprintf(stderr, "firmware parser rejected document: %d\n", err);
    }
    return err == ESP_OK ? 0 : 1;
}
