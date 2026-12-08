/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lwip/ip_addr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *key;
    const char *value;
} mdns_txt_item_t;

typedef struct mdns_ip_addr_s {
    struct mdns_ip_addr_s *next;
    ip_addr_t addr;
} mdns_ip_addr_t;

typedef struct mdns_result_s {
    struct mdns_result_s *next;
    const char *hostname;
    const char *instance_name;
    mdns_ip_addr_t *addr;
    mdns_txt_item_t *txt;
    size_t txt_count;
    uint16_t port;
} mdns_result_t;

esp_err_t mdns_init(void);
void mdns_free(void);
esp_err_t mdns_hostname_set(const char *name);
esp_err_t mdns_instance_name_set(const char *name);
esp_err_t mdns_service_add(const char *name, const char *type, const char *proto, uint16_t port,
                           mdns_txt_item_t *txt, size_t count);
esp_err_t mdns_service_remove(const char *type, const char *proto);
esp_err_t mdns_query_ptr(const char *type, const char *proto, uint32_t timeout, size_t maximum,
                         mdns_result_t **out);
void mdns_query_results_free(mdns_result_t *results);
unsigned host_mdns_active(void);

#ifdef __cplusplus
}
#endif
