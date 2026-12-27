/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// The real IM host composition with every owned service and backend replaced through -Wl,--wrap.
#include <assert.h>
#include <string.h>

#include "claw_im_feishu.h"
#include "claw_im_host.h"
#include "claw_im_qq.h"
#include "claw_im_tg.h"
#include "claw_im_wechat.h"
#include "unity.h"

enum { TG, QQ, FEISHU, WECHAT, LOCAL, BACKENDS };

#define HOST_AGENT        ((agent_host_handle_t)(uintptr_t)7)
#define HOST_GATEWAY      ((claw_im_gateway_handle_t)(uintptr_t)9)
#define HOST_CATALOG      ((claw_im_catalog_handle_t)(uintptr_t)11)
#define HOST_SESSION      ((claw_im_session_handle_t)(uintptr_t)12)
#define HOST_WECHAT_QR    ((claw_im_wechat_qr_handle_t)(uintptr_t)8)
#define HOST_SESSION_ID   3
#define HOST_REQUEST_ID   9
#define HOST_STOP_MS      100
#define HOST_PATH_BYTES   128
#define HOST_TYPE_BYTES   32

typedef struct {
    unsigned starts[BACKENDS], stops[BACKENDS], sets[BACKENDS], creates[BACKENDS], deletes[BACKENDS];
    int fail_start;
    unsigned decisions;
    unsigned session_deletes, catalog_deletes, routed_messages, published_events;
    unsigned cleared_requests, cleared_inputs, closed_sessions, forgotten_sessions, catalog_notifies;
    char catalog_path[HOST_PATH_BYTES], tg_root[HOST_PATH_BYTES], published_type[HOST_TYPE_BYTES];
    claw_im_gateway_inbound_handler_fn inbound_handler;
    void *inbound_ctx;
    claw_im_catalog_publish_fn web_input;
    void *web_ctx;
    bool withdrawn;
    agent_host_observer_cb_t agent_observer;
    void *agent_observer_ctx;
} host_probe_t;

static host_probe_t s_probe;

void claw_test_case_setup(void)
{
    memset(&s_probe, 0, sizeof(s_probe));
    s_probe.fail_start = -1;
}

// Doubles run on the Unity task inside claw_im_host_* calls.
esp_err_t __wrap_agent_host_add_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *ctx)
{
    assert(h == HOST_AGENT && !s_probe.agent_observer);
    s_probe.agent_observer = cb;
    s_probe.agent_observer_ctx = ctx;
    return ESP_OK;
}

esp_err_t __wrap_agent_host_remove_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *ctx)
{
    assert(h == HOST_AGENT && cb == s_probe.agent_observer && ctx == s_probe.agent_observer_ctx);
    s_probe.agent_observer = NULL;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_create(const claw_im_session_config_t *c, claw_im_session_handle_t *out)
{
    (void)c;
    *out = HOST_SESSION;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_delete(claw_im_session_handle_t h)
{
    assert(h == HOST_SESSION);
    ++s_probe.session_deletes;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t id, uint32_t request)
{
    assert(h == HOST_SESSION && id == HOST_SESSION_ID && request == HOST_REQUEST_ID);
    ++s_probe.cleared_requests;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t id)
{
    assert(h == HOST_SESSION && id == HOST_SESSION_ID);
    ++s_probe.cleared_inputs;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t id)
{
    assert(h == HOST_SESSION && id == HOST_SESSION_ID);
    ++s_probe.closed_sessions;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_forget(claw_im_session_handle_t h, uint32_t id)
{
    assert(h == HOST_SESSION && id == HOST_SESSION_ID);
    ++s_probe.forgotten_sessions;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_publish_message(claw_im_session_handle_t h, const char *source, const char *channel,
                                                 const char *chat_id, claw_agent_session_persistence_t persistence,
                                                 const char *text, const char *sender_id, const char *message_id)
{
    ++s_probe.routed_messages;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_session_get_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                                   uint32_t session_id, uint32_t *request_id)
{
    *request_id = session_id == HOST_SESSION_ID && !strcmp(chat_id, "1") ? HOST_REQUEST_ID : 0;
    return ESP_OK;
}

bool __wrap_agent_host_session_operation(agent_host_handle_t h, uint32_t id, agent_host_operation_t *out)
{
    assert(h == HOST_AGENT && id == HOST_SESSION_ID);
    if (s_probe.withdrawn) {
        return false;
    }
    out->request_id = HOST_REQUEST_ID;
    out->code = 4821;
    return true;
}

esp_err_t __wrap_agent_host_session_respond_im(agent_host_handle_t h, const char *channel, const char *chat, const char *sender,
                                               uint32_t session, uint32_t request, const char *reply)
{
    assert(h == HOST_AGENT && session == HOST_SESSION_ID && request == HOST_REQUEST_ID);
    TEST_ASSERT_EQUAL_STRING("1", chat);
    if (!strcmp(channel, "web") && strcmp(sender, "alice")) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (!strcmp(channel, "web") && strcmp(reply, "取消")) {
        return ESP_ERR_INVALID_ARG;
    }
    TEST_ASSERT_EQUAL_STRING("alice", sender);
    TEST_ASSERT_EQUAL_STRING(!strcmp(channel, "telegram") ? "确认 4821" : "取消", reply);
    ++s_probe.decisions;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_catalog_create(const claw_im_catalog_config_t *c, claw_im_catalog_handle_t *out)
{
    s_probe.web_input = c->publish_input;
    s_probe.web_ctx = c->publish_ctx;
    strlcpy(s_probe.catalog_path, c->path, sizeof(s_probe.catalog_path));
    *out = HOST_CATALOG;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_catalog_delete(claw_im_catalog_handle_t h)
{
    ++s_probe.catalog_deletes;
    return ESP_OK;
}

void __wrap_claw_im_catalog_notify(claw_im_catalog_handle_t h)
{
    assert(h == HOST_CATALOG);
    ++s_probe.catalog_notifies;
}

esp_err_t __wrap_claw_im_gateway_create(const claw_im_gateway_config_t *c, claw_im_gateway_handle_t *out)
{
    s_probe.inbound_handler = c->inbound_handler;
    s_probe.inbound_ctx = c->inbound_user_ctx;
    *out = HOST_GATEWAY;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_gateway_stop(claw_im_gateway_handle_t h, uint32_t ms)
{
    return ESP_OK;
}

esp_err_t __wrap_claw_im_gateway_delete(claw_im_gateway_handle_t h)
{
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *c, claw_im_wechat_qr_handle_t *out)
{
    *out = HOST_WECHAT_QR;
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t h, uint32_t ms)
{
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t h)
{
    return ESP_OK;
}

static esp_err_t started(int backend)
{
    ++s_probe.starts[backend];
    return s_probe.fail_start == backend ? ESP_FAIL : ESP_OK;
}

static esp_err_t stopped(int backend)
{
    ++s_probe.stops[backend];
    return ESP_OK;
}

static esp_err_t deleted(int backend, const void *h)
{
    if (h) {
        ++s_probe.deletes[backend];
    }
    return ESP_OK;
}

static esp_err_t configured(int backend)
{
    ++s_probe.sets[backend];
    return ESP_OK;
}

esp_err_t __wrap_claw_im_tg_create(const claw_im_tg_config_t *c, claw_im_tg_handle_t *out)
{
    ++s_probe.creates[TG];
    strlcpy(s_probe.tg_root, c->storage_root_dir, sizeof(s_probe.tg_root));
    *out = (claw_im_tg_handle_t)(uintptr_t)(TG + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_im_tg_start(claw_im_tg_handle_t h)
{
    return started(TG);
}

esp_err_t __wrap_claw_im_tg_stop(claw_im_tg_handle_t h, uint32_t ms)
{
    return stopped(TG);
}

esp_err_t __wrap_claw_im_tg_delete(claw_im_tg_handle_t h)
{
    return deleted(TG, h);
}

esp_err_t __wrap_claw_im_tg_set_token(claw_im_tg_handle_t h, const char *token)
{
    return configured(TG);
}

esp_err_t __wrap_claw_im_qq_create(const claw_im_qq_config_t *c, claw_im_qq_handle_t *out)
{
    ++s_probe.creates[QQ];
    *out = (claw_im_qq_handle_t)(uintptr_t)(QQ + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_im_qq_start(claw_im_qq_handle_t h)
{
    return started(QQ);
}

esp_err_t __wrap_claw_im_qq_stop(claw_im_qq_handle_t h, uint32_t ms)
{
    return stopped(QQ);
}

esp_err_t __wrap_claw_im_qq_delete(claw_im_qq_handle_t h)
{
    return deleted(QQ, h);
}

esp_err_t __wrap_claw_im_qq_set_credentials(claw_im_qq_handle_t h, const char *app_id, const char *secret, int type)
{
    return configured(QQ);
}

esp_err_t __wrap_claw_im_feishu_create(const claw_im_feishu_config_t *c, claw_im_feishu_handle_t *out)
{
    ++s_probe.creates[FEISHU];
    *out = (claw_im_feishu_handle_t)(uintptr_t)(FEISHU + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_im_feishu_start(claw_im_feishu_handle_t h)
{
    return started(FEISHU);
}

esp_err_t __wrap_claw_im_feishu_stop(claw_im_feishu_handle_t h, uint32_t ms)
{
    return stopped(FEISHU);
}

esp_err_t __wrap_claw_im_feishu_delete(claw_im_feishu_handle_t h)
{
    return deleted(FEISHU, h);
}

esp_err_t __wrap_claw_im_feishu_set_credentials(claw_im_feishu_handle_t h, const char *app_id, const char *secret)
{
    return configured(FEISHU);
}

esp_err_t __wrap_claw_im_wechat_create(const claw_im_wechat_config_t *c, claw_im_wechat_handle_t *out)
{
    ++s_probe.creates[WECHAT];
    *out = (claw_im_wechat_handle_t)(uintptr_t)(WECHAT + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_im_wechat_start(claw_im_wechat_handle_t h)
{
    return started(WECHAT);
}

esp_err_t __wrap_claw_im_wechat_stop(claw_im_wechat_handle_t h, uint32_t ms)
{
    return stopped(WECHAT);
}

esp_err_t __wrap_claw_im_wechat_delete(claw_im_wechat_handle_t h)
{
    return deleted(WECHAT, h);
}

esp_err_t __wrap_claw_im_wechat_set_client(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *client)
{
    return configured(WECHAT);
}

esp_err_t __wrap_claw_im_local_create(const claw_im_local_config_t *c, claw_im_local_handle_t *out)
{
    *out = (claw_im_local_handle_t)(uintptr_t)(LOCAL + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_im_local_start(claw_im_local_handle_t h)
{
    return started(LOCAL);
}

esp_err_t __wrap_claw_im_local_stop(claw_im_local_handle_t h, uint32_t ms)
{
    return stopped(LOCAL);
}

esp_err_t __wrap_claw_im_local_delete(claw_im_local_handle_t h)
{
    return ESP_OK;
}

static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    ++s_probe.published_events;
    strlcpy(s_probe.published_type, event->event_type, sizeof(s_probe.published_type));
    return ESP_OK;
}

static claw_im_host_config_t host_config(void)
{
    claw_im_host_config_t config = CLAW_IM_HOST_DEFAULT_CONFIG();
    config.agent = HOST_AGENT;
    config.catalog_path = "/data/catalog.json";
    config.attachment_root = "/data/attachments";
    return config;
}

static claw_im_host_handle_t create_host(const claw_im_host_config_t *config)
{
    claw_im_host_handle_t host = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_create(config, &host));
    return host;
}

static void destroy_host(claw_im_host_handle_t host)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_stop(host, HOST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_delete(host));
}

static void observe_stream(claw_agent_event_kind_t kind)
{
    const claw_agent_event_t raw = {.kind = kind};
    const agent_host_event_t event = {.kind = AGENT_HOST_STREAM, .session_id = HOST_SESSION_ID, .event = &raw};
    TEST_ASSERT_FALSE(s_probe.agent_observer(&event, s_probe.agent_observer_ctx));
}

TEST_CASE("im host starts only Local and keeps Agent bookkeeping without claiming events", "[im][host]")
{
    const claw_im_host_config_t config = host_config();
    claw_im_host_handle_t host = create_host(&config);
    TEST_ASSERT_EQUAL_PTR(HOST_GATEWAY, claw_im_host_get_gateway(host));
    TEST_ASSERT_EQUAL_PTR(HOST_SESSION, claw_im_host_get_session(host));
    TEST_ASSERT_EQUAL_PTR(HOST_CATALOG, claw_im_host_get_catalog(host));
    TEST_ASSERT_NOT_NULL(claw_im_host_get_local(host));
    TEST_ASSERT_EQUAL_PTR(HOST_WECHAT_QR, claw_im_host_get_wechat_qr(host));
    TEST_ASSERT_EQUAL(1, s_probe.starts[LOCAL]);
    TEST_ASSERT_EQUAL_STRING("/data/catalog.json", s_probe.catalog_path);
    TEST_ASSERT_NULL(s_probe.inbound_handler);
    TEST_ASSERT_NOT_NULL(s_probe.agent_observer);
    const agent_host_event_t responded = {.kind = AGENT_HOST_RESPONDED, .session_id = HOST_SESSION_ID, .request_id = HOST_REQUEST_ID};
    TEST_ASSERT_FALSE(s_probe.agent_observer(&responded, s_probe.agent_observer_ctx));
    TEST_ASSERT_EQUAL(1, s_probe.cleared_requests);
    TEST_ASSERT_EQUAL(0, s_probe.catalog_notifies);
    observe_stream(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA);
    observe_stream(CLAW_AGENT_EVENT_KIND_OUTPUT_END);
    TEST_ASSERT_EQUAL(0, s_probe.catalog_notifies);
    observe_stream(CLAW_AGENT_EVENT_KIND_TURN_ENDED);
    observe_stream(CLAW_AGENT_EVENT_KIND_CLOSED);
    TEST_ASSERT_EQUAL(1, s_probe.cleared_inputs);
    TEST_ASSERT_EQUAL(1, s_probe.closed_sessions);
    TEST_ASSERT_EQUAL(2, s_probe.catalog_notifies);
    const agent_host_event_t removed = {.kind = AGENT_HOST_DELETED, .session_id = HOST_SESSION_ID};
    TEST_ASSERT_FALSE(s_probe.agent_observer(&removed, s_probe.agent_observer_ctx));
    TEST_ASSERT_EQUAL(1, s_probe.forgotten_sessions);
    destroy_host(host);
    TEST_ASSERT_EQUAL(1, s_probe.session_deletes);
    TEST_ASSERT_EQUAL(1, s_probe.catalog_deletes);
    TEST_ASSERT_NULL(s_probe.agent_observer);
}

TEST_CASE("im host settings create, update, free and roll back only the targeted backend", "[im][host]")
{
    telegram_settings_t tg = {.telegram_enabled = "false"};
    qq_settings_t qq = {.qq_msg_type = "0", .qq_enabled = "false"};
    feishu_settings_t feishu = {.feishu_enabled = "false"};
    wechat_settings_t wechat = {.wechat_enabled = "false"};
    const claw_im_host_config_t config = host_config();
    claw_im_host_handle_t host = create_host(&config);
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_telegram(host, &tg));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_qq(host, &qq));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_feishu(host, &feishu));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_wechat(host, &wechat));
    for (unsigned i = 0; i < LOCAL; ++i) {
        TEST_ASSERT_EQUAL(0, s_probe.starts[i]);
        TEST_ASSERT_EQUAL(0, s_probe.creates[i]);
    }
    strcpy(tg.telegram_enabled, "true");
    strcpy(tg.tg_bot_token, "token");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_telegram(host, &tg));
    TEST_ASSERT_EQUAL(1, s_probe.starts[TG]);
    TEST_ASSERT_EQUAL(1, s_probe.creates[TG]);
    TEST_ASSERT_EQUAL(0, s_probe.stops[TG]);
    TEST_ASSERT_EQUAL_STRING("/data/attachments", s_probe.tg_root);
    strcpy(qq.qq_enabled, "true");
    strcpy(qq.qq_app_id, "id");
    strcpy(qq.qq_app_secret, "secret");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_qq(host, &qq));
    TEST_ASSERT_EQUAL(1, s_probe.starts[QQ]);
    TEST_ASSERT_EQUAL(1, s_probe.starts[TG]);
    TEST_ASSERT_EQUAL(0, s_probe.stops[TG]);
    TEST_ASSERT_EQUAL(0, s_probe.stops[QQ]);
    strcpy(tg.telegram_enabled, "false");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_telegram(host, &tg));
    TEST_ASSERT_EQUAL(1, s_probe.stops[TG]);
    TEST_ASSERT_EQUAL(1, s_probe.deletes[TG]);
    strcpy(tg.telegram_enabled, "true");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_telegram(host, &tg));
    TEST_ASSERT_EQUAL(2, s_probe.creates[TG]);
    TEST_ASSERT_EQUAL(2, s_probe.starts[TG]);
    TEST_ASSERT_EQUAL(0, s_probe.stops[QQ]);
    strcpy(qq.qq_msg_type, "bad");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_host_apply_qq(host, &qq));
    TEST_ASSERT_EQUAL(0, s_probe.stops[QQ]);
    strcpy(wechat.wechat_enabled, "true");
    strcpy(wechat.wechat_token, "token");
    s_probe.fail_start = WECHAT;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_im_host_apply_wechat(host, &wechat));
    s_probe.fail_start = -1;
    strcpy(wechat.wechat_enabled, "false");
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_wechat(host, &wechat));
    TEST_ASSERT_EQUAL(1, s_probe.deletes[WECHAT]);
    TEST_ASSERT_EQUAL(0, s_probe.stops[QQ]);
    destroy_host(host);
}

TEST_CASE("im host requires explicit paths and limits and routes inbound messages and events", "[im][host]")
{
    claw_im_host_config_t config = host_config();
    claw_im_host_handle_t host = NULL;
    config.attachment_root = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_host_create(&config, &host));
    TEST_ASSERT_NULL(host);
    config = host_config();
    config.max_inbound_file_bytes = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_im_host_create(&config, &host));
    TEST_ASSERT_NULL(host);
    config = host_config();
    config.publish = publish;
    host = create_host(&config);
    TEST_ASSERT_NOT_NULL(s_probe.inbound_handler);
    telegram_settings_t tg = {.telegram_enabled = "true", .tg_bot_token = "token"};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_host_apply_telegram(host, &tg));
    const claw_im_gateway_inbound_event_t message = {
        .source = "telegram", .channel = "telegram", .chat_id = "1", .message_id = "m1", .text = "hello"
    };
    TEST_ASSERT_EQUAL(ESP_OK, s_probe.inbound_handler(&message, s_probe.inbound_ctx));
    TEST_ASSERT_EQUAL(1, s_probe.routed_messages);
    TEST_ASSERT_EQUAL(0, s_probe.published_events);
    claw_im_gateway_inbound_event_t button = {
        .channel = "telegram", .chat_id = "1", .sender_id = "alice", .event_type = CLAW_IM_APPROVAL_EVENT, .text = "claw:y:0000000300000008"
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.inbound_handler(&button, s_probe.inbound_ctx));
    button.text = "claw:y:0000000300000009";
    button.chat_id = "2";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.inbound_handler(&button, s_probe.inbound_ctx));
    button.chat_id = "1";
    TEST_ASSERT_EQUAL(ESP_OK, s_probe.inbound_handler(&button, s_probe.inbound_ctx));
    button.channel = "feishu";
    button.text = "claw:n:0000000300000009";
    TEST_ASSERT_EQUAL(ESP_OK, s_probe.inbound_handler(&button, s_probe.inbound_ctx));
    button.channel = "qq";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, s_probe.inbound_handler(&button, s_probe.inbound_ctx));
    TEST_ASSERT_EQUAL(2, s_probe.decisions);

    // A Web reply stays bound to the displayed operation, even after withdrawal.
    claw_event_t web = {
        .source = "web", .source_channel = "web", .chat_id = "1", .sender_id = "alice",
        .session_id = HOST_SESSION_ID, .text = "取消"
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.web_input(&web, s_probe.web_ctx));
    web.request_id = HOST_REQUEST_ID + 1;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.web_input(&web, s_probe.web_ctx));
    web.request_id = HOST_REQUEST_ID;
    strcpy(web.sender_id, "bob");
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, s_probe.web_input(&web, s_probe.web_ctx));
    strcpy(web.sender_id, "alice");
    web.text = "确认 0000";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, s_probe.web_input(&web, s_probe.web_ctx));
    web.text = "取消";
    TEST_ASSERT_EQUAL(ESP_OK, s_probe.web_input(&web, s_probe.web_ctx));
    s_probe.withdrawn = true;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.web_input(&web, s_probe.web_ctx));
    web.request_id = 0;
    web.text = "确认 4821";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_probe.web_input(&web, s_probe.web_ctx));
    TEST_ASSERT_EQUAL(3, s_probe.decisions);
    TEST_ASSERT_EQUAL(1, s_probe.routed_messages);
    const claw_im_gateway_inbound_event_t reaction = {
        .source = "telegram", .channel = "telegram", .chat_id = "1", .message_id = "m2", .event_type = "reaction"
    };
    TEST_ASSERT_EQUAL(ESP_OK, s_probe.inbound_handler(&reaction, s_probe.inbound_ctx));
    TEST_ASSERT_EQUAL(1, s_probe.published_events);
    TEST_ASSERT_EQUAL_STRING("reaction", s_probe.published_type);
    destroy_host(host);
}
