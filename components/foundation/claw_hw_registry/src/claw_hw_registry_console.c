/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Console `hwmap` command: dump hardware leases without holding the registry lock while printing.
#include "claw_hw_registry_console.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"

#define HWMAP_QUERY_ATTEMPTS 3

static int hwmap_command(void *ctx, int argc, char **argv)
{
    const char *resource = NULL;
    if (argc != 1) {
        if (argc != 3 || strcmp(argv[1], "query") != 0) {
            printf("Usage: hwmap [query <resource>]\n");
            return 1;
        }
        resource = argv[2];
    }
    size_t count = 0, capacity = 0;
    claw_hw_entry_t *entries = NULL;
    esp_err_t err = ESP_OK;
    // The registry may grow between sizing and copying; retry a bounded number of times.
    for (unsigned attempt = 0; attempt < HWMAP_QUERY_ATTEMPTS; attempt++) {
        err = claw_hw_registry_query(ctx, resource, entries, capacity, &count);
        if (err != ESP_ERR_INVALID_SIZE) {
            break;
        }
        free(entries);
        entries = calloc(count, sizeof(*entries));
        if (!entries) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        capacity = count;
    }
    if (err == ESP_OK) {
        printf("%-28s %-10s %-9s %-10s %s\n", "RESOURCE", "SHARING", "USE_COUNT", "CLAIM_ID", "USED_BY");
        for (size_t i = 0; i < count; i++) {
            const claw_hw_entry_t *entry = &entries[i];
            printf("%-28s %-10s %-9u %-10" PRIu64 " %s\n", entry->resource,
                   entry->policy == CLAW_HW_SHARED ? "SHARED" : "EXCLUSIVE", (unsigned)entry->users, entry->claim_id,
                   entry->owner[0] ? entry->owner : "(free)");
        }
        printf("(%u rows)\n", (unsigned)count);
    } else {
        printf("hwmap: %s\n", esp_err_to_name(err));
    }
    free(entries);
    return err == ESP_OK ? 0 : 1;
}

esp_err_t claw_hw_registry_console_register(claw_hw_registry_handle_t registry)
{
    if (!registry) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_console_cmd_t command = {
        .command = "hwmap",
        .help = "Dump the hardware lease registry: hwmap [query <resource>]",
        .func_w_context = hwmap_command,
        .context = registry,
    };
    return esp_console_cmd_register(&command);
}
