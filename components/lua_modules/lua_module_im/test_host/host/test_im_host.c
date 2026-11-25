/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_host.h"
#include "claw_im_tg.h"
#include "claw_im_qq.h"
#include "claw_im_feishu.h"
#include "claw_im_wechat.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned starts[5], stops[5], sets[5], creates[5], deletes[5];
static int fail_start = -1;
static unsigned session_deletes, catalog_deletes, routed_messages, published_events;
static char catalog_path[128], tg_root[128], published_type[32];
static claw_im_gateway_inbound_handler_fn inbound_handler;
static void *inbound_ctx;
static agent_host_observer_cb_t agent_observer;
static void *agent_observer_ctx;
static unsigned cleared_requests, cleared_inputs, closed_sessions, forgotten_sessions, catalog_notifies;
esp_err_t agent_host_add_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *ctx)
{
    assert(h && !agent_observer);
    agent_observer = cb;
    agent_observer_ctx = ctx;
    return ESP_OK;
}

esp_err_t agent_host_remove_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *ctx)
{
    assert(h && cb == agent_observer && ctx == agent_observer_ctx);
    agent_observer = NULL;
    return ESP_OK;
}

esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t id, uint32_t request)
{
    assert(h && id == 3 && request == 9);
    ++cleared_requests;
    return ESP_OK;
}

esp_err_t claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t id)
{
    assert(h && id == 3);
    ++cleared_inputs;
    return ESP_OK;
}

esp_err_t claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t id)
{
    assert(h && id == 3);
    ++closed_sessions;
    return ESP_OK;
}

esp_err_t claw_im_session_forget(claw_im_session_handle_t h, uint32_t id)
{
    assert(h && id == 3);
    ++forgotten_sessions;
    return ESP_OK;
}

void claw_im_catalog_notify(claw_im_catalog_handle_t h)
{
    assert(h);
    ++catalog_notifies;
}

static void observe_stream(claw_agent_event_kind_t kind)
{
    const claw_agent_event_t raw = {.kind = kind};
    const agent_host_event_t event = {.kind = AGENT_HOST_STREAM, .session_id = 3, .event = &raw};
    assert(!agent_observer(&event, agent_observer_ctx));
}

esp_err_t claw_im_catalog_create(const claw_im_catalog_config_t *c, claw_im_catalog_handle_t *out)
{
    strlcpy(catalog_path, c->path, sizeof(catalog_path));
    *out = (void *)(size_t)11;
    return ESP_OK;
}

esp_err_t claw_im_catalog_delete(claw_im_catalog_handle_t h)
{
    ++catalog_deletes;
    return ESP_OK;
}

esp_err_t claw_im_session_create(const claw_im_session_config_t *c, claw_im_session_handle_t *out)
{
    *out = (void *)(size_t)12;
    return ESP_OK;
}

esp_err_t claw_im_session_delete(claw_im_session_handle_t h)
{
    ++session_deletes;
    return ESP_OK;
}

esp_err_t claw_im_session_publish_message(claw_im_session_handle_t h, const char *source, const char *channel, const char *chat_id,
                                          claw_agent_session_persistence_t persistence, const char *text, const char *sender_id,
                                          const char *message_id)
{
    ++routed_messages;
    return ESP_OK;
}

esp_err_t claw_im_session_get_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                            uint32_t session_id, uint32_t *request_id)
{
    *request_id = 0;
    return ESP_OK;
}

static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    ++published_events;
    strlcpy(published_type, event->event_type, sizeof(published_type));
    return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
    return 0;
}

uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *c, uint32_t maximum)
{
    return maximum;
}

esp_err_t claw_im_tg_create(const claw_im_tg_config_t *c, claw_im_tg_handle_t *out)
{
    ++creates[0];
    strlcpy(tg_root, c->storage_root_dir, sizeof(tg_root));
    *out = (void *)(size_t)1;
    return ESP_OK;
}

esp_err_t claw_im_tg_start(claw_im_tg_handle_t h)
{
    ++starts[0];
    return fail_start == 0 ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_im_tg_stop(claw_im_tg_handle_t h, uint32_t ms)
{
    ++stops[0];
    return ESP_OK;
}

esp_err_t claw_im_tg_delete(claw_im_tg_handle_t h)
{
    if (h) {
        ++deletes[0];
    }
    return ESP_OK;
}

esp_err_t claw_im_qq_create(const claw_im_qq_config_t *c, claw_im_qq_handle_t *out)
{
    ++creates[1];
    *out = (void *)(size_t)2;
    return ESP_OK;
}

esp_err_t claw_im_qq_start(claw_im_qq_handle_t h)
{
    ++starts[1];
    return fail_start == 1 ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_im_qq_stop(claw_im_qq_handle_t h, uint32_t ms)
{
    ++stops[1];
    return ESP_OK;
}

esp_err_t claw_im_qq_delete(claw_im_qq_handle_t h)
{
    if (h) {
        ++deletes[1];
    }
    return ESP_OK;
}

esp_err_t claw_im_feishu_create(const claw_im_feishu_config_t *c, claw_im_feishu_handle_t *out)
{
    ++creates[2];
    *out = (void *)(size_t)3;
    return ESP_OK;
}

esp_err_t claw_im_feishu_start(claw_im_feishu_handle_t h)
{
    ++starts[2];
    return fail_start == 2 ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_im_feishu_stop(claw_im_feishu_handle_t h, uint32_t ms)
{
    ++stops[2];
    return ESP_OK;
}

esp_err_t claw_im_feishu_delete(claw_im_feishu_handle_t h)
{
    if (h) {
        ++deletes[2];
    }
    return ESP_OK;
}

esp_err_t claw_im_wechat_create(const claw_im_wechat_config_t *c, claw_im_wechat_handle_t *out)
{
    ++creates[3];
    *out = (void *)(size_t)4;
    return ESP_OK;
}

esp_err_t claw_im_wechat_start(claw_im_wechat_handle_t h)
{
    ++starts[3];
    return fail_start == 3 ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_im_wechat_stop(claw_im_wechat_handle_t h, uint32_t ms)
{
    ++stops[3];
    return ESP_OK;
}

esp_err_t claw_im_wechat_delete(claw_im_wechat_handle_t h)
{
    if (h) {
        ++deletes[3];
    }
    return ESP_OK;
}

esp_err_t claw_im_local_create(const claw_im_local_config_t *c, claw_im_local_handle_t *out)
{
    *out = (void *)(size_t)5;
    return ESP_OK;
}

esp_err_t claw_im_local_start(claw_im_local_handle_t h)
{
    ++starts[4];
    return fail_start == 4 ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_im_local_stop(claw_im_local_handle_t h, uint32_t ms)
{
    ++stops[4];
    return ESP_OK;
}

esp_err_t claw_im_local_delete(claw_im_local_handle_t h)
{
    return ESP_OK;
}

esp_err_t claw_im_tg_set_token(claw_im_tg_handle_t h, const char *v)
{
    ++sets[0];
    return ESP_OK;
}

esp_err_t claw_im_qq_set_credentials(claw_im_qq_handle_t h, const char *a, const char *b, int type)
{
    ++sets[1];
    return ESP_OK;
}

esp_err_t claw_im_feishu_set_credentials(claw_im_feishu_handle_t h, const char *a, const char *b)
{
    ++sets[2];
    return ESP_OK;
}

esp_err_t claw_im_wechat_set_client(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *v)
{
    ++sets[3];
    return ESP_OK;
}

esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *c, claw_im_gateway_handle_t *o)
{
    inbound_handler = c->inbound_handler;
    inbound_ctx = c->inbound_user_ctx;
    *o = (void *)9;
    return ESP_OK;
}

esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t h, uint32_t ms)
{
    return ESP_OK;
}

esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t h)
{
    return ESP_OK;
}

esp_err_t claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *c, claw_im_wechat_qr_handle_t *o)
{
    *o = (void *)8;
    return ESP_OK;
}

esp_err_t claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t h, uint32_t ms)
{
    return ESP_OK;
}

esp_err_t claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t h)
{
    return ESP_OK;
}

int main(void)
{
    telegram_settings_t tg = {.telegram_enabled = "false"};
    qq_settings_t qq = {.qq_msg_type = "0", .qq_enabled = "false"};
    feishu_settings_t feishu = {.feishu_enabled = "false"};
    wechat_settings_t wechat = {.wechat_enabled = "false"};
    claw_im_host_handle_t host = NULL;
    claw_im_host_config_t config = CLAW_IM_HOST_DEFAULT_CONFIG();
    config.agent = (agent_host_handle_t)(size_t)7;
    config.catalog_path = "/data/catalog.json";
    config.attachment_root = "/data/attachments";
    assert(claw_im_host_create(&config, &host) == ESP_OK);
    assert(claw_im_host_get_gateway(host) && claw_im_host_get_session(host) && claw_im_host_get_catalog(host));
    assert(claw_im_host_get_local(host) && claw_im_host_get_wechat_qr(host) && starts[4] == 1);
    assert(!strcmp(catalog_path, "/data/catalog.json") && inbound_handler == NULL);

    // Agent Session bookkeeping follows observer events and never claims them.
    assert(agent_observer);
    const agent_host_event_t responded = {.kind = AGENT_HOST_RESPONDED, .session_id = 3, .request_id = 9};
    const agent_host_event_t deleted = {.kind = AGENT_HOST_DELETED, .session_id = 3};
    assert(!agent_observer(&responded, agent_observer_ctx) && cleared_requests == 1 && !catalog_notifies);
    observe_stream(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA);
    observe_stream(CLAW_AGENT_EVENT_KIND_OUTPUT_END);
    assert(!catalog_notifies);
    observe_stream(CLAW_AGENT_EVENT_KIND_TURN_ENDED);
    observe_stream(CLAW_AGENT_EVENT_KIND_CLOSED);
    assert(cleared_inputs == 1 && closed_sessions == 1 && catalog_notifies == 2);
    assert(!agent_observer(&deleted, agent_observer_ctx) && forgotten_sessions == 1);
    assert(claw_im_host_apply_telegram(host, &tg) == ESP_OK);
    assert(claw_im_host_apply_qq(host, &qq) == ESP_OK);
    assert(claw_im_host_apply_feishu(host, &feishu) == ESP_OK);
    assert(claw_im_host_apply_wechat(host, &wechat) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) {
        assert(!starts[i] && !creates[i]);
    }
    strcpy(tg.telegram_enabled, "true"); strcpy(tg.tg_bot_token, "token");
    assert(claw_im_host_apply_telegram(host, &tg) == ESP_OK);
    assert(starts[0] == 1 && creates[0] == 1 && !stops[0] && !strcmp(tg_root, "/data/attachments"));
    strcpy(qq.qq_enabled, "true"); strcpy(qq.qq_app_id, "id"); strcpy(qq.qq_app_secret, "secret");
    assert(claw_im_host_apply_qq(host, &qq) == ESP_OK);
    assert(starts[1] == 1 && starts[0] == 1 && !stops[0] && !stops[1]);
    strcpy(tg.telegram_enabled, "false");
    assert(claw_im_host_apply_telegram(host, &tg) == ESP_OK);
    assert(stops[0] == 1 && deletes[0] == 1);
    strcpy(tg.telegram_enabled, "true");
    assert(claw_im_host_apply_telegram(host, &tg) == ESP_OK);
    assert(creates[0] == 2 && starts[0] == 2 && !stops[1]);
    strcpy(qq.qq_msg_type, "bad");
    assert(claw_im_host_apply_qq(host, &qq) == ESP_ERR_INVALID_ARG);
    assert(!stops[1]);
    strcpy(wechat.wechat_enabled, "true"); strcpy(wechat.wechat_token, "token");
    fail_start = 3;
    assert(claw_im_host_apply_wechat(host, &wechat) == ESP_FAIL);
    fail_start = -1;
    strcpy(wechat.wechat_enabled, "false");
    assert(claw_im_host_apply_wechat(host, &wechat) == ESP_OK);
    assert(deletes[3] == 1 && !stops[1]);
    assert(claw_im_host_stop(host, 100) == ESP_OK);
    assert(claw_im_host_delete(host) == ESP_OK);
    host = NULL;
    assert(session_deletes == 1 && catalog_deletes == 1 && !agent_observer);

    // Paths and limits have no hidden defaults.
    claw_im_host_config_t routed = config;
    routed.attachment_root = NULL;
    assert(claw_im_host_create(&routed, &host) == ESP_ERR_INVALID_ARG && !host);
    routed = config;
    routed.max_inbound_file_bytes = 0;
    assert(claw_im_host_create(&routed, &host) == ESP_ERR_INVALID_ARG && !host);

    // Inbound routing.
    routed = config;
    routed.publish = publish;
    assert(claw_im_host_create(&routed, &host) == ESP_OK && inbound_handler);
    assert(claw_im_host_apply_telegram(host, &tg) == ESP_OK);
    const claw_im_gateway_inbound_event_t message = {.source = "telegram", .channel = "telegram", .chat_id = "1",
                                                     .message_id = "m1", .text = "hello"
                                                    };
    assert(inbound_handler(&message, inbound_ctx) == ESP_OK && routed_messages == 1 && !published_events);
    const claw_im_gateway_inbound_event_t reaction = {.source = "telegram", .channel = "telegram", .chat_id = "1",
                                                      .message_id = "m2", .event_type = "reaction"
                                                     };
    assert(inbound_handler(&reaction, inbound_ctx) == ESP_OK && published_events == 1 && !strcmp(published_type, "reaction"));
    assert(claw_im_host_stop(host, 100) == ESP_OK);
    assert(claw_im_host_delete(host) == ESP_OK);
    puts("PASS: inactive backends allocate nothing; targeted updates, disable/free, enable/recreate, rollback, explicit config, Agent observer and inbound routing");
}
