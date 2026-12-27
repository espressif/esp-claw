/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MCP_SERVER_FAKE_SESSION_BYTES 33

/*
 * Wrapped esp_http_server, mDNS, rename() and esp_timer_get_time(). Requests run the registered handler in the calling
 * task, so a response is complete when mcp_server_fake_request() returns.
 */
typedef enum {
    MCP_SERVER_FAKE_FAIL_START,        /*!< Next httpd_start() returns ESP_ERR_NO_MEM */
    MCP_SERVER_FAKE_FAIL_REGISTRATION, /*!< Next httpd_register_uri_handler() returns ESP_FAIL */
    MCP_SERVER_FAKE_FAIL_STOP,         /*!< Next httpd_stop() returns ESP_FAIL */
} mcp_server_fake_fault_t;

typedef struct {
    char *body; /*!< Response body, owned by the caller */
    char session[MCP_SERVER_FAKE_SESSION_BYTES];
    int status;
} mcp_server_fake_response_t;

void mcp_server_fake_reset(void);

void mcp_server_fake_fail(mcp_server_fake_fault_t fault);

/* The next rename() onto target from an MCP workspace fails with EIO. */
void mcp_server_fake_fail_rename(const char *target);

bool mcp_server_fake_rename_pending(void);

/* Configuration passed to the last httpd_start(), including failed starts. */
const httpd_config_t *mcp_server_fake_config(void);

bool mcp_server_fake_mdns_active(void);

void mcp_server_fake_advance_time(int64_t us);

mcp_server_fake_response_t mcp_server_fake_request(httpd_method_t method, const char *body, const char *session,
                                                   const char *protocol, const char *origin);

#ifdef __cplusplus
}
#endif
