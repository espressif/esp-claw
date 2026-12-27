/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Console `auto` command: inspect and edit router rules, and inject test events.
#include "claw_event_router_console.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_console.h"

#define AUTO_USAGE "Usage: auto <reload|rules|rule|add_rule|update_rule|delete_rule|last|emit_message|emit_trigger> ..."

typedef int (*auto_fn_t)(const claw_event_router_console_config_t *config, int argc, char **argv);

static int report(esp_err_t err, const char *name, const char *done)
{
    if (err != ESP_OK) {
        printf("%s failed: %s\n", name, esp_err_to_name(err));
        return 1;
    }
    printf("%s\n", done);
    return 0;
}

static int print_owned(esp_err_t err, const char *name, char *output)
{
    if (err == ESP_OK) {
        printf("%s\n", output);
    } else {
        printf("%s failed: %s\n", name, esp_err_to_name(err));
    }
    free(output);
    return err == ESP_OK ? 0 : 1;
}

static int usage(const char *text)
{
    printf("Usage: %s\n", text);
    return 1;
}

static char *join_args(int argc, char **argv, int start)
{
    size_t length = 1;
    for (int i = start; i < argc; ++i) {
        length += strlen(argv[i]) + 1;
    }
    char *text = calloc(1, length);
    for (int i = start; text && i < argc; ++i) {
        if (i > start) {
            strcat(text, " ");
        }
        strcat(text, argv[i]);
    }
    return text;
}

static int auto_reload(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return report(claw_event_router_reload(config->router), "auto_reload", "automation rules reloaded");
}

static int auto_rules(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char *output = NULL;
    esp_err_t err = claw_event_router_list_rules_json(config->router, &output);
    return print_owned(err, "auto_rules", output);
}

static int auto_rule(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc != 2) {
        return usage("auto_rule <id>");
    }
    char *output = NULL;
    esp_err_t err = claw_event_router_get_rule_json(config->router, argv[1], &output);
    return print_owned(err, "auto_rule", output);
}

static int auto_last(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    claw_event_router_result_t *result = calloc(1, sizeof(*result));
    if (!result) {
        return 1;
    }
    esp_err_t err = claw_event_router_get_last_result(config->router, result);
    if (err == ESP_OK) {
        printf("matched=%s matched_rules=%" PRIu32 " action_count=%" PRIu32 " failed_actions=%" PRIu32
               " route=%d handled_at_ms=%" PRId64 "\n",
               result->matched_rules ? "true" : "false", result->matched_rules, result->action_count,
               result->failed_actions, (int)result->route, result->handled_at_ms);
        printf("first_rule_id=%s\n", result->first_rule_id[0] ? result->first_rule_id : "-");
        printf("ack=%s\n", result->ack[0] ? result->ack : "-");
        printf("last_error=%s\n", esp_err_to_name(result->last_error));
    } else {
        printf("auto_last failed: %s\n", esp_err_to_name(err));
    }
    free(result);
    return err == ESP_OK ? 0 : 1;
}

static int auto_add_rule(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc != 2) {
        return usage("auto_add_rule <rule_json>");
    }
    return report(claw_event_router_add_rule_json(config->router, argv[1]), "auto_add_rule", "automation rule added");
}

static int auto_update_rule(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc != 2) {
        return usage("auto_update_rule <rule_json>");
    }
    return report(claw_event_router_update_rule_json(config->router, argv[1]), "auto_update_rule",
                  "automation rule updated");
}

static int auto_delete_rule(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc != 2) {
        return usage("auto_delete_rule <id>");
    }
    return report(claw_event_router_delete_rule(config->router, argv[1]), "auto_delete_rule", "automation rule deleted");
}

static int auto_emit_message(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc < 5) {
        return usage("auto_emit_message <source> <channel> <chat_id> <text>");
    }
    if (!config->emit_message) {
        return report(ESP_ERR_NOT_SUPPORTED, "auto_emit_message", "");
    }
    char *text = join_args(argc, argv, 4);
    if (!text) {
        printf("Out of memory\n");
        return 1;
    }
    esp_err_t err = config->emit_message(argv[1], argv[2], argv[3], text, config->emit_message_ctx);
    free(text);
    if (err != ESP_OK) {
        return report(err, "auto_emit_message", "");
    }
    printf("message event published via %s to %s:%s\n", argv[1], argv[2], argv[3]);
    return 0;
}

static int auto_emit_trigger(const claw_event_router_console_config_t *config, int argc, char **argv)
{
    if (argc != 5) {
        return usage("auto_emit_trigger <source> <event_type> <event_key> <payload_json>");
    }
    cJSON *json = cJSON_Parse(argv[4]);
    bool object = cJSON_IsObject(json);
    cJSON_Delete(json);
    if (!object) {
        printf("payload_json must be a JSON object\n");
        return 1;
    }
    esp_err_t err = claw_event_router_publish_trigger(config->router, argv[1], argv[2], argv[3], argv[4]);
    if (err != ESP_OK) {
        return report(err, "auto_emit_trigger", "");
    }
    printf("trigger event published via %s type=%s key=%s\n", argv[1], argv[2], argv[3]);
    return 0;
}

static const struct {
    const char *name;
    auto_fn_t fn;
} s_subcommands[] = {
    {"reload", auto_reload},           {"rules", auto_rules},
    {"rule", auto_rule},               {"last", auto_last},
    {"add_rule", auto_add_rule},       {"update_rule", auto_update_rule},
    {"delete_rule", auto_delete_rule}, {"emit_message", auto_emit_message},
    {"emit_trigger", auto_emit_trigger},
};

static int auto_command(void *ctx, int argc, char **argv)
{
    if (argc >= 2) {
        for (size_t i = 0; i < sizeof(s_subcommands) / sizeof(s_subcommands[0]); ++i) {
            if (!strcmp(argv[1], s_subcommands[i].name)) {
                return s_subcommands[i].fn(ctx, argc - 1, &argv[1]);
            }
        }
        printf("Unknown auto subcommand: %s\n", argv[1]);
    }
    printf(AUTO_USAGE "\n");
    return 1;
}

esp_err_t claw_event_router_console_register(const claw_event_router_console_config_t *config)
{
    if (!config || !config->router) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_console_cmd_t command = {
        .command = "auto",
        .help = "Automation operations: auto "
        "<reload|rules|rule|add_rule|update_rule|delete_rule|last|emit_message|emit_trigger> ...",
        .func_w_context = auto_command,
        .context = (void *)config,
    };
    return esp_console_cmd_register(&command);
}
