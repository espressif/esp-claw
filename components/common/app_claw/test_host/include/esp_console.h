#pragma once
#include "esp_err.h"
typedef struct {
    const char *command, *help;
    int (*func_w_context)(void *, int, char **);
    void *context;
} esp_console_cmd_t;
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command);
