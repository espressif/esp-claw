/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Console composition: the engine and every command belong to their own components.
#include "app_cli.h"
#include <stdlib.h>
#include "agent_host_console.h"
#include "claw_console.h"
#include "claw_event_router_console.h"
#include "claw_hw_registry_console.h"
#include "claw_lua_console.h"
#include "esp_check.h"
#include "sdkconfig.h"
#if CONFIG_APP_SCHEDULER
#include "claw_scheduler_console.h"
#endif

static const char *TAG = "app_cli";

struct app_cli_t {
    agent_host_console_handle_t agent;
    app_cli_services_t services;
    claw_event_router_console_config_t router; // Borrowed by the `auto` command until the console is deleted.
    claw_console_handle_t console;
};

static esp_err_t emit_im_message(const char *source, const char *channel, const char *chat_id, const char *text,
                                 void *ctx)
{
    struct app_cli_t *cli = ctx;
    return claw_im_session_publish_message(cli->services.sessions, source, channel, chat_id,
                                           CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, text, "console", "cli-msg");
}

static esp_err_t register_commands(void *ctx)
{
    struct app_cli_t *cli = ctx;
    ESP_RETURN_ON_ERROR(agent_host_console_register_commands(cli->agent), TAG, "Register Agent commands");
    ESP_RETURN_ON_ERROR(claw_hw_registry_console_register(cli->services.hardware), TAG, "Register hwmap");
    ESP_RETURN_ON_ERROR(claw_lua_console_register(cli->services.lua), TAG, "Register Lua console");
#if CONFIG_APP_SCHEDULER
    if (cli->services.scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_console_register(cli->services.scheduler), TAG, "Register scheduler");
    }
#endif
    if (cli->services.router) {
        cli->router = (claw_event_router_console_config_t) {
            .router = cli->services.router, .emit_message = emit_im_message, .emit_message_ctx = cli
        };
        ESP_RETURN_ON_ERROR(claw_event_router_console_register(&cli->router), TAG, "Register automation");
    }
    return ESP_OK;
}

esp_err_t app_cli_create(agent_host_handle_t agent, app_cli_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(agent && ret_handle, ESP_ERR_INVALID_ARG, TAG, "invalid CLI arguments");
    struct app_cli_t *cli = calloc(1, sizeof(*cli));
    ESP_RETURN_ON_FALSE(cli, ESP_ERR_NO_MEM, TAG, "no memory for CLI");
    esp_err_t err = agent_host_console_create(agent, &cli->agent);
    if (err != ESP_OK) {
        free(cli);
        return err;
    }
    *ret_handle = cli;
    return ESP_OK;
}

esp_err_t app_cli_start(app_cli_handle_t cli, const app_cli_services_t *services)
{
    ESP_RETURN_ON_FALSE(cli && !cli->console, ESP_ERR_INVALID_STATE, TAG, "CLI not created");
    ESP_RETURN_ON_FALSE(services && services->hardware && services->lua && services->sessions, ESP_ERR_INVALID_ARG,
                        TAG, "CLI services are required");
    cli->services = *services;
    const claw_console_config_t config = {
        .prompt = "app> ",
        .banner = "Type 'help', 'skill list', 'auto rules', or 'auto last'",
        .register_commands = register_commands,
        .ctx = cli,
    };
    // On failure the application rollback deletes the retained state after the worker quiesces.
    ESP_RETURN_ON_ERROR(claw_console_create(&config, &cli->console), TAG, "Create console");
    return claw_console_start(cli->console);
}

void app_cli_request_stop(app_cli_handle_t cli)
{
    if (cli && cli->console) {
        (void)claw_console_request_stop(cli->console);
    }
}

esp_err_t app_cli_join(app_cli_handle_t cli, uint32_t timeout_ms)
{
    return cli && cli->console ? claw_console_join(cli->console, timeout_ms) : ESP_OK;
}

esp_err_t app_cli_delete(app_cli_handle_t cli)
{
    if (!cli) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(claw_console_delete(cli->console), TAG, "Delete console");
    cli->console = NULL;
    ESP_RETURN_ON_ERROR(agent_host_console_delete(cli->agent), TAG, "Delete Agent console");
    free(cli);
    return ESP_OK;
}
