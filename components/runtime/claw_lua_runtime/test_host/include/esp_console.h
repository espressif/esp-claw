/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include <stddef.h>
typedef struct {
    const char *command, *help;
    int (*func_w_context)(void *, int, char **);
    void *context;
} esp_console_cmd_t;
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command);

typedef struct {
    size_t max_cmdline_length;
} esp_console_config_t;
#define ESP_CONSOLE_CONFIG_DEFAULT()                                                                                   \
    (esp_console_config_t)                                                                                             \
    {                                                                                                                  \
        .max_cmdline_length = 256                                                                                      \
    }
esp_err_t esp_console_init(const esp_console_config_t *);
esp_err_t esp_console_deinit(void);
esp_err_t esp_console_register_help_command(void);
esp_err_t esp_console_deregister_help_command(void);
esp_err_t esp_console_run(const char *, int *);
void esp_console_get_completion(const char *, void *);
char *esp_console_get_hint(const char *, int *, int *);
