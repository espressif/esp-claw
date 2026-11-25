/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
#include <openssl/md5.h>
typedef MD5_CTX md5_context_t;
void esp_rom_md5_init(md5_context_t *ctx);
void esp_rom_md5_update(md5_context_t *ctx, const void *bytes, uint32_t size);
void esp_rom_md5_final(uint8_t *digest, md5_context_t *ctx);
