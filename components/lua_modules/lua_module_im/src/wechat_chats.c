/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_internal.h"
#include "claw_utils_string.h"
#include <stdlib.h>
#include <string.h>
static void clear_chat(claw_im_wechat_handle_t h, size_t index)
{
    struct wechat_chat_t *entry = &h->chats[index];
    if (entry->context) {
        size_t size = strlen(entry->context) + 1;
        h->context_bytes -= size;
        volatile char *p = entry->context;
        for (size_t i = 0; i < size; i++) {
            p[i] = 0;
        }
        free(entry->context);
    }
    memset(entry, 0, sizeof(*entry));
}

void wechat_clear_chats(claw_im_wechat_handle_t h)
{
    for (size_t i = 0; i < WECHAT_CHAT_ITEMS; i++) {
        clear_chat(h, i);
    }
    h->chat_next = 0;
}

static size_t find_chat(claw_im_wechat_handle_t h, const char *chat)
{
    for (size_t i = 0; i < WECHAT_CHAT_ITEMS; i++) {
        if (!strcmp(chat, h->chats[i].id)) {
            return i;
        }
    }
    return WECHAT_CHAT_ITEMS;
}

esp_err_t wechat_remember_context(claw_im_wechat_handle_t h, const char *chat, const char *token)
{
    if (!token || !*token) {
        return ESP_OK;
    }
    if (!wechat_api_text_valid(chat, CLAW_IM_CHAT_BYTES - 1, false) ||
            !wechat_api_text_valid(token, CLAW_IM_WECHAT_CONTEXT_BYTES, false)) {
        return ESP_ERR_INVALID_ARG;
    }
    char *copy = claw_utils_string_dup(token);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(h->chats_mutex, pdMS_TO_TICKS(WECHAT_LOCK_MS)) != pdTRUE) {
        free(copy);
        return ESP_ERR_TIMEOUT;
    }
    size_t index = find_chat(h, chat), size = strlen(copy) + 1;
    if (index == WECHAT_CHAT_ITEMS) {
        index = h->chat_next;
        h->chat_next = (index + 1) % WECHAT_CHAT_ITEMS;
    }
    unsigned stage = !strcmp(h->chats[index].id, chat) ? h->chats[index].stage_count : 0;
    clear_chat(h, index);
    while (h->context_bytes + size > WECHAT_CONTEXT_TOTAL_BYTES) {
        size_t next = h->chat_next;
        h->chat_next = (next + 1) % WECHAT_CHAT_ITEMS;
        if (next != index) {
            clear_chat(h, next);
        }
    }
    strcpy(h->chats[index].id, chat);
    h->chats[index].context = copy;
    h->chats[index].stage_count = stage;
    h->context_bytes += size;
    xSemaphoreGive(h->chats_mutex);
    return ESP_OK;
}

static esp_err_t snapshot(claw_im_wechat_handle_t h, const char *chat, const char *event, bool track_stage,
                          char **context, unsigned *stage)
{
    *context = NULL;
    *stage = 0;
    if (xSemaphoreTake(h->chats_mutex, pdMS_TO_TICKS(WECHAT_LOCK_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    size_t index = find_chat(h, chat);
    esp_err_t err = ESP_OK;
    if (index < WECHAT_CHAT_ITEMS && h->chats[index].context) {
        *context = claw_utils_string_dup(h->chats[index].context);
        if (!*context) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK && track_stage) {
        if (index == WECHAT_CHAT_ITEMS) {
            index = h->chat_next;
            h->chat_next = (index + 1) % WECHAT_CHAT_ITEMS;
            clear_chat(h, index);
            strcpy(h->chats[index].id, chat);
        }
        struct wechat_chat_t *entry = &h->chats[index];
        if (!event || strcmp(event, "agent_stage")) {
            entry->stage_count = 0;
        } else if (entry->stage_count <= WECHAT_STAGE_LIMIT + 1) {
            entry->stage_count++;
        }
        *stage = entry->stage_count;
    }
    xSemaphoreGive(h->chats_mutex);
    return err;
}

esp_err_t wechat_send_message(const claw_im_gateway_message_t *m, void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    char *context = NULL;
    unsigned stage = 0;
    esp_err_t err = snapshot(h, m->chat_id, m->event_type, true, &context, &stage);
    claw_im_gateway_message_t effective = *m;
    if (stage == WECHAT_STAGE_LIMIT + 1) {
        effective.message = "后续处理步骤将合并到最终回复中。";
    }
    if (err == ESP_OK && stage <= WECHAT_STAGE_LIMIT + 1) {
        err = claw_im_wechat_api_send_text(h->api, &effective, context);
    }
    free(context);
    return err;
}

esp_err_t wechat_send_image(const claw_im_gateway_media_t *m, void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    char *context = NULL;
    unsigned stage = 0;
    esp_err_t err = snapshot(h, m->chat_id, NULL, false, &context, &stage);
    if (err == ESP_OK) {
        err = claw_im_wechat_api_send_image(h->api, m, context);
    }
    free(context);
    return err;
}
