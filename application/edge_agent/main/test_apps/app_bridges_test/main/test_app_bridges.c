/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// IM, router and App doubles drive the production application bridge with synthetic agent_host events.
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_bridges.h"
#include "claw_im_session.h"
#include "claw_test_runner.h"
#include "unity.h"
#include "wifi_manager.h"

#define TEST_SESSION_ID  7
#define TEST_WIFI_SSID   "Home \"5G\""
#define TEST_WIFI_IP     "192.168.1.23"
#define TEST_WIFI_REASON 201 // WIFI_REASON_NO_AP_FOUND

static bool s_bridges_active;
static char s_wifi_event_type[16];
static char s_wifi_event_payload[96];
static atomic_uint s_bridge_outputs;
static atomic_uint s_bridge_requests;
static atomic_uint s_bridge_cleared;
static atomic_bool s_im_pending;
static atomic_bool s_fail_publish;
static atomic_uint s_delivery_updates;
static app_bridges_t s_test_bridges;

int64_t __real_esp_timer_get_time(void);

int64_t __wrap_esp_timer_get_time(void)
{
    if (!s_bridges_active) {
        return __real_esp_timer_get_time();
    }
    return 1;
}

esp_err_t wifi_manager_get_status(wifi_manager_handle_t handle, wifi_manager_status_t *status)
{
    (void)handle;
    *status = (wifi_manager_status_t) {
        .sta_connected = true, .sta_ssid = TEST_WIFI_SSID, .sta_ip = TEST_WIFI_IP
    };
    return ESP_OK;
}

esp_err_t claw_event_router_publish_trigger(claw_event_router_handle_t h, const char *source, const char *type,
                                            const char *key, const char *payload_json)
{
    (void)h;
    assert(strcmp(source, APP_WIFI_EVENT_SOURCE) == 0 && strcmp(key, APP_WIFI_EVENT_KEY) == 0);
    snprintf(s_wifi_event_type, sizeof(s_wifi_event_type), "%s", type);
    snprintf(s_wifi_event_payload, sizeof(s_wifi_event_payload), "%s", payload_json);
    return ESP_OK;
}

esp_err_t agent_host_session_input_async(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id,
                                         uint32_t request, const char *text, const agent_host_input_control_t *control)
{
    (void)h;
    (void)ctx;
    (void)id;
    (void)request;
    (void)text;
    (void)control;
    assert(false);
    return ESP_FAIL;
}

esp_err_t claw_app_service_send_command(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                        const char *app_id, const char *command, const char *payload,
                                        claw_app_command_id_t receipt)
{
    assert(handle == (claw_app_service_handle_t)&s_test_bridges);
    assert(source->host->source == CLAW_EXECUTION_ROUTER && !source->instance);
    assert(strcmp(source->rule, "agent-to-ui") == 0 && strcmp(app_id, "panel") == 0);
    assert(strcmp(command, "show") == 0 && strcmp(payload, "{}") == 0);
    strcpy(receipt, "1234567890abcdef");
    return ESP_OK;
}

esp_err_t claw_im_host_record_delivery(claw_im_host_handle_t h, uint32_t session_id, uint32_t request_id, bool processed)
{
    (void)h;
    (void)request_id;
    assert(session_id == TEST_SESSION_ID && processed);
    atomic_fetch_add(&s_delivery_updates, 1);
    return ESP_OK;
}

esp_err_t claw_scheduler_service_complete_event(claw_scheduler_service_handle_t h, const char *id, esp_err_t result)
{
    (void)h;
    (void)id;
    (void)result;
    assert(false);
    return ESP_FAIL;
}

esp_err_t claw_scheduler_service_handle_time_sync(claw_scheduler_service_handle_t h)
{
    (void)h;
    assert(false);
    return ESP_FAIL;
}

claw_im_gateway_handle_t claw_im_host_get_gateway(claw_im_host_handle_t h)
{
    (void)h;
    return NULL;
}

esp_err_t claw_im_gateway_try_send_message_async(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message,
                                                 claw_im_gateway_send_complete_fn complete, void *ctx)
{
    (void)h;
    if (!strcmp(message->channel, "web")) {
        TEST_ASSERT_NOT_NULL(ctx);
        *(bool *)ctx = message->agent_output;
        complete(ESP_OK, ctx);
        return ESP_OK;
    }
    TEST_ASSERT_EQUAL_STRING("chat-A", message->chat_id);
    TEST_ASSERT_EQUAL_UINT(TEST_SESSION_ID, message->session_id);
    TEST_ASSERT_EQUAL_UINT(11, message->approval_request);
    TEST_ASSERT_NOT_NULL(strstr(message->message, "weather"));
    TEST_ASSERT_NULL(strstr(message->message, "allow "));
    if (!strcmp(message->channel, "qq")) {
        TEST_ASSERT_NOT_NULL(strstr(message->message, "确认 4821"));
    } else {
        TEST_ASSERT_EQUAL_STRING("telegram", message->channel);
        TEST_ASSERT_NOT_NULL(strstr(message->message, "按钮"));
        TEST_ASSERT_NULL(strstr(message->message, "4821"));
    }
    complete(ESP_OK, ctx);
    return ESP_OK;
}

claw_im_session_handle_t claw_im_host_get_session(claw_im_host_handle_t h)
{
    (void)h;
    return (void *)1;
}

void claw_im_catalog_notify(claw_im_catalog_handle_t h)
{
    (void)h;
}

esp_err_t claw_im_session_note_input_request(claw_im_session_handle_t h, const char *channel, const char *chat,
                                             uint32_t id, uint32_t request)
{
    assert(h);
    assert(channel && strcmp(chat, "chat-A") == 0 && id && request);
    atomic_store(&s_im_pending, true);
    return ESP_OK;
}

esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t id, uint32_t request)
{
    assert(h);
    assert(id && request);
    atomic_store(&s_im_pending, false);
    atomic_fetch_add(&s_bridge_cleared, 1);
    return ESP_OK;
}

esp_err_t claw_event_router_publish_native(claw_event_router_handle_t h, const claw_event_t *e, const char *principal)
{
    (void)h;
    assert(principal && strcmp(principal, APP_ROUTER_AGENT_PRINCIPAL) == 0);
    assert(strcmp(e->source, "agent") == 0);
    assert(e->session_id);
    assert(e->payload_json);
    if (strcmp(e->content_type, "input_request") == 0) {
        assert(atomic_load(&s_im_pending));
        assert(strstr(e->text, "lua_exec"));
        atomic_fetch_add(&s_bridge_requests, 1);
        return atomic_load(&s_fail_publish) ? ESP_FAIL : ESP_OK;
    }
    if (strcmp(e->content_type, "text") == 0) {
        assert(strcmp(e->text, "hello") == 0);
        atomic_fetch_add(&s_bridge_outputs, 1);
    }
    return ESP_OK;
}

static void send_wifi_event(wifi_manager_event_id_t id, uint16_t reason)
{
    app_bridges_t bridges = {0};
    const wifi_manager_event_t event = {.id = id, .reason = reason};
    s_wifi_event_type[0] = '\0';
    app_bridges_wifi_event(&event, &bridges);
}

static esp_err_t publish_agent(claw_agent_event_t *raw, const char *text)
{
    static const agent_host_reply_route_t route = {
        .channel = "web", .chat_id = "chat-A", .correlation_id = "A", .request_id = 101
    };
    const agent_host_event_t view = {
        .kind = AGENT_HOST_STREAM, .session_id = TEST_SESSION_ID, .turn_id = 1, .event = raw, .route = &route, .text = text
    };
    return app_bridges_agent_event(&view, &s_test_bridges);
}

void claw_test_case_setup(void)
{
    s_wifi_event_type[0] = '\0';
    s_wifi_event_payload[0] = '\0';
    atomic_store(&s_bridge_outputs, 0);
    atomic_store(&s_bridge_requests, 0);
    atomic_store(&s_bridge_cleared, 0);
    atomic_store(&s_im_pending, false);
    atomic_store(&s_fail_publish, false);
    atomic_store(&s_delivery_updates, 0);
    s_bridges_active = true;
}

void claw_test_case_teardown(void)
{
    s_bridges_active = false;
}

static void web_send_complete(esp_err_t result, void *ctx)
{
    (void)ctx;
    TEST_ASSERT_EQUAL(ESP_OK, result);
}

TEST_CASE("only original Agent text sent back to its own chat belongs to Web IM history", "[app_bridges]")
{
    claw_event_t event = {
        .source = "agent", .event_type = "out_message", .content_type = "text", .text = "reply",
        .target_channel = "web", .target_endpoint = "chat-A", .session_id = TEST_SESSION_ID,
    };
    claw_execution_context_t execution = {
        .source = CLAW_EXECUTION_ROUTER, .principal = APP_ROUTER_AGENT_PRINCIPAL, .session_id = TEST_SESSION_ID,
    };
    bool agent_output = false;
    claw_event_router_action_context_t action = {
        .execution = &execution, .native_event = &event, .complete = web_send_complete, .complete_ctx = &agent_output,
    };
    claw_event_router_message_t input = {.channel = "web", .chat_id = "chat-A", .message = "reply"};
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_TRUE(agent_output);

    input.message = "rewritten";
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_FALSE(agent_output);
    input.message = "reply";
    input.chat_id = "chat-B";
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_FALSE(agent_output);
    input.chat_id = "chat-A";
    action.native_event = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_FALSE(agent_output);
    action.native_event = &event;
    execution.event_hops = 1;
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_FALSE(agent_output);
    execution.event_hops = 0;
    strcpy(event.content_type, "error");
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_send_message(&s_test_bridges, &input, &action));
    TEST_ASSERT_FALSE(agent_output);
}

TEST_CASE("app_bridges routes app commands, validates delivery authority, maintains IM pending state and publishes Wi-Fi events", "[app_bridges]")
{
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_ROUTER};
    app_bridges_t bridges = {.apps = (claw_app_service_handle_t) &s_test_bridges};
    claw_router_command_id_t receipt;
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_app_command(&bridges, &host, "agent-to-ui", "panel", "show", "{}", receipt));
    TEST_ASSERT_EQUAL_STRING("1234567890abcdef", receipt);

    claw_event_t *e = calloc(1, sizeof(*e));
    claw_event_router_result_t *r = calloc(1, sizeof(*r));
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_NOT_NULL(r);
    strcpy(e->source, "agent");
    strcpy(e->event_type, "out_message");
    e->session_id = TEST_SESSION_ID;
    r->action_count = 1;
    r->route = CLAW_EVENT_ROUTER_PROCESSED;
    claw_execution_context_t ctx = {
        .source = CLAW_EXECUTION_MODEL, .principal = APP_ROUTER_AGENT_PRINCIPAL, .session_id = TEST_SESSION_ID
    };
    app_bridges_on_result(e, r, &ctx, &s_test_bridges);
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_delivery_updates));
    ctx.source = CLAW_EXECUTION_ROUTER;
    ctx.session_id = TEST_SESSION_ID + 1;
    app_bridges_on_result(e, r, &ctx, &s_test_bridges);
    ctx.session_id = TEST_SESSION_ID;
    ctx.event_hops = 1;
    app_bridges_on_result(e, r, &ctx, &s_test_bridges);
    ctx.event_hops = 0;
    ctx.principal = "native-event-ingress";
    app_bridges_on_result(e, r, &ctx, &s_test_bridges);
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_delivery_updates));
    ctx.principal = APP_ROUTER_AGENT_PRINCIPAL;
    app_bridges_on_result(e, r, &ctx, &s_test_bridges);
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_delivery_updates));
    free(e);
    e = NULL;
    free(r);
    r = NULL;

    claw_agent_event_t delta = {.kind = CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, .data.text_delta.text = "he"};
    TEST_ASSERT_EQUAL(ESP_OK, publish_agent(&delta, NULL));
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_bridge_outputs));
    claw_agent_event_t end = {.kind = CLAW_AGENT_EVENT_KIND_OUTPUT_END};
    TEST_ASSERT_EQUAL(ESP_OK, publish_agent(&end, "hello"));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_bridge_outputs));
    claw_agent_event_t request = {.kind = CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED};
    request.data.input_requested = (claw_agent_input_requested_event_t) {
        .request_id = 9, .kind = CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL, .reason = "need access",
        .tool_call = {.id = "call-1", .name = "lua_exec", .arguments_json = "{}"}
    };
    atomic_store(&s_fail_publish, true);
    TEST_ASSERT_EQUAL(ESP_FAIL, publish_agent(&request, NULL));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_bridge_requests));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_bridge_cleared));
    TEST_ASSERT_FALSE(atomic_load(&s_im_pending));
    atomic_store(&s_fail_publish, false);
    request.data.input_requested.request_id = 10;
    TEST_ASSERT_EQUAL(ESP_OK, publish_agent(&request, NULL));
    TEST_ASSERT_EQUAL_UINT(2, atomic_load(&s_bridge_requests));
    TEST_ASSERT_EQUAL_UINT(1, atomic_load(&s_bridge_cleared));
    TEST_ASSERT_TRUE(atomic_load(&s_im_pending));

    // The browser reads the snapshot. Only external channels need an outbound prompt.
    atomic_store(&s_im_pending, false);
    request.data.input_requested = (claw_agent_input_requested_event_t) {
        .request_id = 11, .kind = CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL,
        .tool_call = {.id = "call-2", .name = "app.remove", .arguments_json = "{\"app_id\":\"weather\"}"}
    };
    TEST_ASSERT_EQUAL(ESP_OK, publish_agent(&request, NULL));
    TEST_ASSERT_FALSE(atomic_load(&s_im_pending));
    agent_host_reply_route_t route = {.channel = "qq", .chat_id = "chat-A", .correlation_id = "A"};
    const agent_host_event_t view = {
        .kind = AGENT_HOST_STREAM, .session_id = TEST_SESSION_ID, .turn_id = 1, .event = &request, .route = &route, .approval_code = 4821
    };
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_agent_event(&view, &s_test_bridges));
    TEST_ASSERT_TRUE(atomic_load(&s_im_pending));
    strcpy(route.channel, "telegram");
    TEST_ASSERT_EQUAL(ESP_OK, app_bridges_agent_event(&view, &s_test_bridges));
    TEST_ASSERT_EQUAL_UINT(2, atomic_load(&s_bridge_requests));

    send_wifi_event(WIFI_MANAGER_EVENT_STA_CONNECTED, 0);
    TEST_ASSERT_EQUAL_STRING(APP_WIFI_EVENT_CONNECTED, s_wifi_event_type);
    TEST_ASSERT_EQUAL_STRING("{\"ssid\":\"Home \\\"5G\\\"\",\"ip\":\"" TEST_WIFI_IP "\"}", s_wifi_event_payload);
    send_wifi_event(WIFI_MANAGER_EVENT_STA_DISCONNECTED, TEST_WIFI_REASON);
    TEST_ASSERT_EQUAL_STRING(APP_WIFI_EVENT_DISCONNECTED, s_wifi_event_type);
    TEST_ASSERT_EQUAL_STRING("{\"reason\":201}", s_wifi_event_payload);
    send_wifi_event(WIFI_MANAGER_EVENT_CONFIG_APPLIED, 0);
    TEST_ASSERT_EQUAL('\0', s_wifi_event_type[0]);
}
