/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Standalone point exports packaged scripts through the same native MCP service.
#include "mcp_point_tools.h"
#include "claw_paths.h"
#include <stdlib.h>
#include <stdio.h>
static const struct {
    const char *name, *file, *description;
    const char *properties[6];
    size_t count;
} exports[] = {
    {"lua.run_script", "run", "Run a DATA/SYSTEM Lua script and return its value", {"path", "args", "timeout_ms"}, 3},
    {
        "lua.run_script_async",
        "start",
        "Start a job within this MCP session and request deadline",
        {"path", "args", "timeout_ms", "name", "exclusive", "replace"},
        6
    },
    {"lua.list_async_jobs", "list", "List this MCP session's jobs", {"status"}, 1},
    {"lua.get_async_job", "get", "Read a job snapshot in this MCP session", {"job_id", "name"}, 2},
    {"lua.stop_async_job", "stop", "Request cancellation in this MCP session", {"job_id", "name", "wait_ms"}, 3},
    {"lua.stop_all_async_jobs", "stop_all", "Cancel matching jobs in this MCP session", {"exclusive", "wait_ms"}, 2},
};
esp_err_t mcp_point_tools_register(claw_mcp_server_handle_t server)
{
    for (size_t i = 0; i < sizeof(exports) / sizeof(*exports); ++i) {
        char *path = NULL;
        if (asprintf(&path, "%s/scripts/mcp_point/%s.lua", claw_paths_get(CLAW_PATH_SYSTEM), exports[i].file) < 0) {
            return ESP_ERR_NO_MEM;
        }
        claw_mcp_script_config_t config = {.name = exports[i].name,
                                           .description = exports[i].description,
                                           .path = path,
                                           .timeout_ms = 120000,
                                           .property_count = exports[i].count
                                          };
        for (size_t j = 0; j < config.property_count; ++j) {
            config.properties[j] = exports[i].properties[j];
        }
        esp_err_t err = claw_mcp_server_register_script(server, &config);
        free(path);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
