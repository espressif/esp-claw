/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Convert the fixed Rust HTTP ABI to the headers of the selected ESP-IDF.
 * New SDK fields remain at their zero/default values. */
#include <stdlib.h>
#include "claw_rs_http_config.h"

esp_http_client_handle_t claw_rs_http_client_init(const claw_rs_http_config_t *config)
{
    if (!config) {
        return NULL;
    }
    /* SDK configs exceed the firmware's small-stack local-variable budget. */
    esp_http_client_config_t *native = calloc(1, sizeof(*native));
    if (!native) {
        return NULL;
    }
    native->url = config->url;
    native->host = config->host;
    native->port = config->port;
    native->username = config->username;
    native->password = config->password;
    native->auth_type = config->auth_type;
    native->path = config->path;
    native->query = config->query;
    native->cert_pem = config->cert_pem;
    native->cert_len = config->cert_len;
    native->client_cert_pem = config->client_cert_pem;
    native->client_cert_len = config->client_cert_len;
    native->client_key_pem = config->client_key_pem;
    native->client_key_len = config->client_key_len;
    native->client_key_password = config->client_key_password;
    native->client_key_password_len = config->client_key_password_len;
    native->tls_version = config->tls_version;
    native->user_agent = config->user_agent;
    native->method = config->method;
    native->timeout_ms = config->timeout_ms;
    native->disable_auto_redirect = config->disable_auto_redirect;
    native->max_redirection_count = config->max_redirection_count;
    native->max_authorization_retries = config->max_authorization_retries;
    native->event_handler = config->event_handler;
    native->transport_type = config->transport_type;
    native->buffer_size = config->buffer_size;
    native->buffer_size_tx = config->buffer_size_tx;
    native->user_data = config->user_data;
    native->is_async = config->is_async;
    native->use_global_ca_store = config->use_global_ca_store;
    native->skip_cert_common_name_check = config->skip_cert_common_name_check;
    native->common_name = config->common_name;
    native->crt_bundle_attach = config->crt_bundle_attach;
    native->keep_alive_enable = config->keep_alive_enable;
    native->keep_alive_idle = config->keep_alive_idle;
    native->keep_alive_interval = config->keep_alive_interval;
    native->keep_alive_count = config->keep_alive_count;
    native->if_name = config->if_name;
    esp_http_client_handle_t client = esp_http_client_init(native);
    free(native);
    return client;
}
