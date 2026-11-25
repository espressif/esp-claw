/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_console.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"

#define SCHEDULER_CLI_JSON_MAX (16 * 1024)

static int scheduler_command(void *ctx, int argc, char **argv)
{
    claw_scheduler_handle_t service = claw_service_ref_acquire(ctx);
    if (!service) {
        puts("Scheduler service is disabled");
        return 1;
    }
    const char *operation = NULL, *id = NULL;
    char *json = NULL, *output = NULL;
    claw_scheduler_item_t *item = NULL;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--id") || !strcmp(argv[i], "-i")) {
            if (++i == argc || id) {
                goto done;
            }
            id = argv[i];
        } else if (!strcmp(argv[i], "--json") || !strcmp(argv[i], "-j")) {
            if (++i == argc || json) {
                goto done;
            }
            size_t length = 0;
            for (int j = i; j < argc; ++j) {
                size_t bytes = strlen(argv[j]) + 1;
                if (bytes > SCHEDULER_CLI_JSON_MAX - length) {
                    err = ESP_ERR_INVALID_SIZE;
                    goto done;
                }
                length += bytes;
            }
            json = calloc(1, length);
            if (!json) {
                err = ESP_ERR_NO_MEM;
                goto done;
            }
            for (; i < argc; ++i) {
                if (*json) {
                    strcat(json, " ");
                } strcat(json, argv[i]);
            }
        } else {
            if (operation) {
                goto done;
            }
            operation = !strcmp(argv[i], "-l") ? "--list" : argv[i];
        }
    }
    if (!operation) {
        goto done;
    }
    if (!strcmp(operation, "--list")) {
        err = claw_scheduler_list_json(service, &output);
    } else if (!strcmp(operation, "--reload")) {
        err = claw_scheduler_reload(service);
    } else if (!strcmp(operation, "--add") || !strcmp(operation, "--update")) {
        if (!json) {
            goto done;
        }
        item = calloc(1, sizeof(*item));
        if (!item) {
            err = ESP_ERR_NO_MEM;
            goto done;
        }
        err = claw_scheduler_parse_item_json_string(json, item);
        if (err == ESP_OK) {
            err = !strcmp(operation, "--add") ? claw_scheduler_add(service, item) : claw_scheduler_update(service, item);
        }
    } else if (id) {
        if (!strcmp(operation, "--get")) {
            err = claw_scheduler_get_state_json(service, id, &output);
        } else if (!strcmp(operation, "--remove")) {
            err = claw_scheduler_remove(service, id);
        } else if (!strcmp(operation, "--enable")) {
            err = claw_scheduler_enable(service, id, true);
        } else if (!strcmp(operation, "--disable")) {
            err = claw_scheduler_enable(service, id, false);
        } else if (!strcmp(operation, "--pause")) {
            err = claw_scheduler_pause(service, id);
        } else if (!strcmp(operation, "--resume")) {
            err = claw_scheduler_resume(service, id);
        } else if (!strcmp(operation, "--trigger")) {
            err = claw_scheduler_trigger_now(service, id);
        }
    }
done:
    if (err != ESP_OK) {
        printf("Scheduler operation failed: %s\n", esp_err_to_name(err));
    } else {
        puts(output ? output : "Scheduler operation accepted");
    }
    claw_service_ref_release(ctx);
    free(item); free(json); free(output);
    return err == ESP_OK ? 0 : 1;
}

esp_err_t claw_scheduler_console_register(claw_service_ref_handle_t scheduler)
{
    if (!scheduler) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_console_cmd_t command = {
        .command = "scheduler", .help = "Scheduler: --list | --reload | --add/--update --json <json> | --get/--remove/--enable/--disable/--pause/--resume/--trigger --id <id>",
        .func_w_context = scheduler_command, .context = scheduler,
    };
    return esp_console_cmd_register(&command);
}
