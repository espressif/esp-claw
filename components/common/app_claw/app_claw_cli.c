/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_im_gateway.h"
#include "app_claw_cli.h"
#include "app_agent_service.h"
#include "app_cli_mailbox.h"
#include "app_console.h"
#include "esp_check.h"
#include <stdatomic.h>
#include "app_claw.h"
#include "claw_hw_registry.h"

#include <inttypes.h>
#include <errno.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linenoise/linenoise.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if CONFIG_APP_CLAW_LUA_RUNTIME
#include "cmd_lua.h"
#include "app_lua_runtime.h"
#endif
#if CONFIG_APP_CLAW_SCHEDULER
#include "cmd_scheduler.h"
#include "app_scheduler.h"
#endif
#include "claw_agent.h"
#include "app_event_router.h"
#include "app_im_session.h"
#include "claw_event_router.h"
#include "claw_skill.h"
#include "cJSON.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_timer.h"
#define CLI_STREAM_CLOSE_MS 5000
#define CLI_TURN_WAIT_MS 130000

static const char *TAG = "app_claw_cli";
static const size_t SKILL_OUTPUT_BUF_SIZE = 64 * 1024;
static const claw_execution_context_t cli_context = {.source = CLAW_EXECUTION_CONSOLE, .principal = "console"};
typedef struct {
    claw_hw_registry_handle_t hardware;
    app_cli_mailbox_handle_t mailbox;
    app_console_handle_t console;
    uint32_t current_session, active_turn, pending_request;
    bool turn_pending;
} cli_state_t;
static _Atomic(cli_state_t *) s_cli;
bool app_claw_cli_observe(const claw_agent_service_event_t *event, void *ctx, esp_err_t *error)
{
    (void)ctx;
    cli_state_t *cli = atomic_load(&s_cli);
    return cli && app_cli_mailbox_observe(cli->mailbox, event, error);
}
static bool cli_session_is_owned(uint32_t id)
{
    return app_cli_mailbox_owns(s_cli->mailbox, id);
}
static void forget_cli_session(uint32_t id)
{
    app_cli_mailbox_forget(s_cli->mailbox, id);
}

static char *join_prompt_args(int argc, char **argv)
{
    char *prompt = NULL;
    size_t prompt_len = 0;
    int i;

    if (argc < 2) {
        return NULL;
    }

    for (i = 1; i < argc; i++) {
        prompt_len += strlen(argv[i]) + 1;
    }

    prompt = calloc(1, prompt_len + 1);
    if (!prompt) {
        return NULL;
    }

    for (i = 1; i < argc; i++) {
        if (i > 1) {
            strcat(prompt, " ");
        }
        strcat(prompt, argv[i]);
    }

    return prompt;
}

static char *join_args_from(int argc, char **argv, int start_index)
{
    char *prompt = NULL;
    size_t prompt_len = 0;
    int i;

    if (argc <= start_index) {
        return NULL;
    }

    for (i = start_index; i < argc; i++) {
        prompt_len += strlen(argv[i]) + 1;
    }

    prompt = calloc(1, prompt_len + 1);
    if (!prompt) {
        return NULL;
    }

    for (i = start_index; i < argc; i++) {
        if (i > start_index) {
            strcat(prompt, " ");
        }
        strcat(prompt, argv[i]);
    }

    return prompt;
}

typedef enum {
    CLI_TURN_DONE = 0,
    CLI_TURN_FAILED = 1,
    CLI_TURN_INPUT_PENDING = 2,
} cli_turn_result_t;

static esp_err_t open_cli_session(uint32_t id)
{
    esp_err_t err = app_cli_mailbox_prepare_open(s_cli->mailbox, id);
    if (err != ESP_OK)
        return err;
    int64_t deadline = esp_timer_get_time() + CLI_STREAM_CLOSE_MS * 1000LL;
    // CLOSED is observed just before the service retires its stream record.
    // Retry only a rejected open; an accepted open is never repeated.
    do {
        err = claw_agent_service_session_open(app_agent_service_get(), &cli_context, id);
        if (err != ESP_ERR_INVALID_STATE)
            break;
        vTaskDelay(pdMS_TO_TICKS(10) ? pdMS_TO_TICKS(10) : 1);
    } while (esp_timer_get_time() < deadline);
    if (err != ESP_OK)
        app_cli_mailbox_open_failed(s_cli->mailbox, id);
    return err;
}
static esp_err_t create_cli_session(uint32_t *out_session_id)
{
    *out_session_id = 0;
    esp_err_t err = claw_agent_service_session_create(app_agent_service_get(), &cli_context,
                                                      CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, out_session_id);
    if (err != ESP_OK)
        return err;
    // Track BEFORE opening: the service may emit immediately on another task.
    err = app_cli_mailbox_track(s_cli->mailbox, *out_session_id);
    if (err == ESP_OK)
        err = open_cli_session(*out_session_id);
    if (err != ESP_OK) {
        esp_err_t removed = claw_agent_service_session_delete(app_agent_service_get(), &cli_context, *out_session_id);
        if (removed == ESP_OK)
            forget_cli_session(*out_session_id);
        else
            printf("Session cleanup failed; retained id=%" PRIu32 ": %s\n", *out_session_id, esp_err_to_name(removed));
        *out_session_id = 0;
    }
    return err;
}
static esp_err_t close_session_stream(uint32_t id)
{
    if (!id)
        return ESP_OK;
    esp_err_t err = app_cli_mailbox_wait_closed(s_cli->mailbox, id, 0);
    if (err == ESP_OK)
        return ESP_OK;
    err = claw_agent_service_session_close(app_agent_service_get(), &cli_context, id);
    // A previous close may still be draining after its wait timed out.
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        return err;
    return app_cli_mailbox_wait_closed(s_cli->mailbox, id, CLI_STREAM_CLOSE_MS);
}

static esp_err_t ensure_current_session(void)
{
    esp_err_t err;

    if (s_cli->current_session != 0) {
        return ESP_OK;
    }
    err = create_cli_session(&s_cli->current_session);
    if (err == ESP_OK) {
        printf("Created ephemeral session %" PRIu32 "\n", s_cli->current_session);
    }
    return err;
}

static cli_turn_result_t receive_and_print(uint32_t session_id, bool track_input)
{
    uint32_t target_turn_id = track_input ? s_cli->active_turn : 0;
    bool saw_error = false;
    for (;;) {
        app_cli_event_t event = {0};
        esp_err_t err = app_cli_mailbox_receive(s_cli->mailbox, session_id, CLI_TURN_WAIT_MS, &event);
        if (err != ESP_OK) {
            printf("Console result unavailable (%s); requesting cancellation; effects may have occurred\n",
                   esp_err_to_name(err));
            (void)claw_agent_service_session_cancel(app_agent_service_get(), &cli_context, session_id);
            return CLI_TURN_FAILED;
        }
        if (event.kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED && event.origin == CLAW_AGENT_TURN_ORIGIN_USER &&
            !target_turn_id) {
            target_turn_id = event.turn_id;
            if (track_input)
                s_cli->active_turn = target_turn_id;
        }
        bool current = target_turn_id && event.turn_id == target_turn_id;
        switch (event.kind) {
        case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
            printf("\nassistant [session=%" PRIu32 " turn=%" PRIu32 "%s]> %s\n", session_id, event.turn_id,
                   current ? "" : " background", event.text ? event.text : "");
            break;
        case CLAW_AGENT_EVENT_KIND_TOOL_CALL:
            printf("[tool turn=%" PRIu32 "] %s\n", event.turn_id, event.text ? event.text : "unknown");
            break;
        case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
            printf("input requested id=%" PRIu32 " turn=%" PRIu32 ": %s\n", event.request_id, event.turn_id,
                   event.text ? event.text : "");
            if (current) {
                if (track_input) {
                    s_cli->pending_request = event.request_id;
                    printf("Use: respond <answer>\n");
                }
                app_cli_event_free(&event);
                return CLI_TURN_INPUT_PENDING;
            }
            break;
        case CLAW_AGENT_EVENT_KIND_ERROR:
            printf("error [turn=%" PRIu32 "]> %s\n", event.turn_id, event.text ? event.text : "unknown");
            if (current)
                saw_error = true;
            break;
        case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
            if (current) {
                if (track_input) {
                    s_cli->active_turn = 0;
                    s_cli->pending_request = 0;
                    s_cli->turn_pending = false;
                }
                app_cli_event_free(&event);
                return saw_error ? CLI_TURN_FAILED : CLI_TURN_DONE;
            }
            break;
        case CLAW_AGENT_EVENT_KIND_CLOSED:
            if (track_input && s_cli->current_session == session_id) {
                s_cli->current_session = s_cli->active_turn = s_cli->pending_request = 0;
                s_cli->turn_pending = false;
            }
            app_cli_event_free(&event);
            printf("session closed\n");
            return CLI_TURN_FAILED;
        default:
            break;
        }
        app_cli_event_free(&event);
    }
}

static cli_turn_result_t submit_and_print(const char *prompt, uint32_t session_id, bool track_input)
{
    esp_err_t err;

    printf("Submitting [session=%" PRIu32 "]...\n", session_id);
    err = claw_agent_service_session_submit(app_agent_service_get(), &cli_context, session_id, prompt);
    if (err != ESP_OK) {
        printf("submit failed: %s\n", esp_err_to_name(err));
        return CLI_TURN_FAILED;
    }
    if (track_input)
        s_cli->turn_pending = true;
    return receive_and_print(session_id, track_input);
}

static int cmd_ask(int argc, char **argv)
{
    char *prompt = NULL;
    esp_err_t err;

    if (argc < 2) {
        printf("Usage: ask <prompt>\n");
        return 1;
    }

    if (s_cli->turn_pending || s_cli->pending_request) {
        printf("A turn is pending; use respond, or switch sessions to close it\n");
        return 1;
    }
    prompt = join_prompt_args(argc, argv);
    if (!prompt) {
        printf("Out of memory\n");
        return 1;
    }

    err = ensure_current_session();
    if (err != ESP_OK) {
        printf("session create failed: %s\n", esp_err_to_name(err));
        free(prompt);
        return 1;
    }

    argc = submit_and_print(prompt, s_cli->current_session, true) == CLI_TURN_FAILED;
    free(prompt);
    return argc;
}

static int cmd_ask_once(int argc, char **argv)
{
    char *prompt = NULL;
    uint32_t session_id = 0;
    cli_turn_result_t turn_result;
    esp_err_t err;
    int rc;

    if (argc < 2) {
        printf("Usage: ask_once <prompt>\n");
        return 1;
    }

    prompt = join_prompt_args(argc, argv);
    if (!prompt) {
        printf("Out of memory\n");
        return 1;
    }

    err = create_cli_session(&session_id);
    if (err != ESP_OK) {
        printf("session create failed: %s\n", esp_err_to_name(err));
        free(prompt);
        return 1;
    }

    turn_result = submit_and_print(prompt, session_id, false);
    if (turn_result == CLI_TURN_INPUT_PENDING) {
        printf("ask_once cannot leave an input request pending; cancelling turn\n");
        claw_agent_service_session_cancel(app_agent_service_get(), &cli_context, session_id);
    }
    rc = turn_result == CLI_TURN_DONE ? 0 : 1;
    err = close_session_stream(session_id);
    if (err != ESP_OK) {
        printf("session close failed: %s\n", esp_err_to_name(err));
        rc = 1;
    }
    if (err == ESP_OK)
        err = claw_agent_service_session_delete(app_agent_service_get(), &cli_context, session_id);
    if (err == ESP_OK)
        forget_cli_session(session_id);
    if (err != ESP_OK) {
        printf("session delete failed: %s\n", esp_err_to_name(err));
        rc = 1;
    }
    free(prompt);
    return rc;
}

static bool parse_session_id(const char *value, uint32_t *out_session_id)
{
    char *end = NULL;
    unsigned long parsed;

    if (!value || !value[0] || !out_session_id) {
        return false;
    }
    parsed = strtoul(value, &end, 10);
    if (!end || *end != '\0' || parsed == 0 || parsed > UINT32_MAX) {
        return false;
    }
    *out_session_id = (uint32_t)parsed;
    return true;
}

static int cmd_session(int argc, char **argv)
{
    uint32_t next_session_id = 0;
    uint32_t previous_session_id = s_cli->current_session;
    bool created_new = false;
    esp_err_t err;

    if (argc == 1) {
        if (s_cli->current_session == 0) {
            printf("Current session: none (next ask creates an ephemeral session)\n");
        } else {
            printf("Current session: %" PRIu32 " (ephemeral)\n", s_cli->current_session);
        }
        return 0;
    }

    if (argc != 2) {
        printf("Usage: session [new|id]\n");
        return 1;
    }

    if (strcmp(argv[1], "new") == 0) {
        err = create_cli_session(&next_session_id);
        created_new = err == ESP_OK;
    } else if (parse_session_id(argv[1], &next_session_id)) {
        if (next_session_id == previous_session_id) {
            printf("Current session: %" PRIu32 "\n", s_cli->current_session);
            return 0;
        }
        if (!cli_session_is_owned(next_session_id)) {
            printf("session %" PRIu32 " is not a CLI-created ephemeral session\n", next_session_id);
            return 1;
        }
        err = open_cli_session(next_session_id);
    } else {
        printf("session id must be a non-zero integer or 'new'\n");
        return 1;
    }
    if (err != ESP_OK) {
        printf("session open failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    if (previous_session_id != 0) {
        err = close_session_stream(previous_session_id);
        if (err != ESP_OK) {
            printf("current session close failed: %s\n", esp_err_to_name(err));
            esp_err_t closed = close_session_stream(next_session_id);
            if (created_new && closed == ESP_OK) {
                if (claw_agent_service_session_delete(app_agent_service_get(), &cli_context, next_session_id) == ESP_OK)
                    forget_cli_session(next_session_id);
            }
            if (closed != ESP_OK)
                printf("Retained closing session %" PRIu32 "\n", next_session_id);
            return 1;
        }
    }

    s_cli->current_session = next_session_id;
    s_cli->active_turn = 0;
    s_cli->pending_request = 0;
    s_cli->turn_pending = false;
    printf("Switched to session: %" PRIu32 "\n", s_cli->current_session);
    return 0;
}

static int cmd_respond(int argc, char **argv)
{
    char *response = NULL;
    esp_err_t err;

    if (argc < 2) {
        printf("Usage: respond <answer>\n");
        return 1;
    }
    if (s_cli->current_session == 0 || s_cli->pending_request == 0) {
        printf("No pending input request\n");
        return 1;
    }

    response = join_prompt_args(argc, argv);
    if (!response) {
        printf("Out of memory\n");
        return 1;
    }
    err = claw_agent_service_session_respond(app_agent_service_get(), &cli_context, s_cli->current_session,
                                             s_cli->pending_request, response);
    free(response);
    if (err != ESP_OK) {
        printf("respond failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    s_cli->pending_request = 0;
    return receive_and_print(s_cli->current_session, true) == CLI_TURN_FAILED;
}

static int cmd_auto_reload(int argc, char **argv)
{
    esp_err_t err;

    (void)argc;
    (void)argv;

    err = claw_event_router_reload(app_event_router_get());
    if (err != ESP_OK) {
        printf("auto_reload failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    printf("automation rules reloaded\n");
    return 0;
}

static int cmd_auto_rules(int argc, char **argv)
{
    char *output = NULL;
    esp_err_t err;

    (void)argc;
    (void)argv;

    err = claw_event_router_list_rules_json(app_event_router_get(), &output);
    if (err != ESP_OK) {
        printf("auto_rules failed: %s\n", esp_err_to_name(err));
        free(output);
        return 1;
    }

    printf("%s\n", output);
    free(output);
    return 0;
}

static int cmd_auto_rule(int argc, char **argv)
{
    char *output = NULL;
    esp_err_t err;

    if (argc != 2) {
        printf("Usage: auto_rule <id>\n");
        return 1;
    }

    err = claw_event_router_get_rule_json(app_event_router_get(), argv[1], &output);
    if (err != ESP_OK) {
        printf("auto_rule failed: %s\n", esp_err_to_name(err));
        free(output);
        return 1;
    }

    printf("%s\n", output);
    free(output);
    return 0;
}

static int cmd_auto_last(int argc, char **argv)
{
    claw_event_router_result_t *result = calloc(1, sizeof(*result));
    if (!result)
        return 1;
    esp_err_t err;

    (void)argc;
    (void)argv;

    err = claw_event_router_get_last_result(app_event_router_get(), result);
    if (err != ESP_OK) {
        printf("auto_last failed: %s\n", esp_err_to_name(err));
        free(result);
        return 1;
    }

    printf("matched=%s matched_rules=%" PRIu32 " action_count=%" PRIu32 " failed_actions=%" PRIu32
           " route=%d handled_at_ms=%" PRId64 "\n",
           result->matched_rules ? "true" : "false", result->matched_rules, result->action_count,
           result->failed_actions, (int)result->route, result->handled_at_ms);
    printf("first_rule_id=%s\n", result->first_rule_id[0] ? result->first_rule_id : "-");
    printf("ack=%s\n", result->ack[0] ? result->ack : "-");
    printf("last_error=%s\n", esp_err_to_name(result->last_error));
    free(result);
    return 0;
}

static int cmd_auto_add_rule(int argc, char **argv)
{
    esp_err_t err;

    if (argc != 2) {
        printf("Usage: auto_add_rule <rule_json>\n");
        return 1;
    }

    err = claw_event_router_add_rule_json(app_event_router_get(), argv[1]);
    if (err != ESP_OK) {
        printf("auto_add_rule failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    printf("automation rule added\n");
    return 0;
}

static int cmd_auto_update_rule(int argc, char **argv)
{
    esp_err_t err;

    if (argc != 2) {
        printf("Usage: auto_update_rule <rule_json>\n");
        return 1;
    }

    err = claw_event_router_update_rule_json(app_event_router_get(), argv[1]);
    if (err != ESP_OK) {
        printf("auto_update_rule failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    printf("automation rule updated\n");
    return 0;
}

static int cmd_auto_delete_rule(int argc, char **argv)
{
    esp_err_t err;

    if (argc != 2) {
        printf("Usage: auto_delete_rule <id>\n");
        return 1;
    }

    err = claw_event_router_delete_rule(app_event_router_get(), argv[1]);
    if (err != ESP_OK) {
        printf("auto_delete_rule failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    printf("automation rule deleted\n");
    return 0;
}

static int cmd_auto_emit_message(int argc, char **argv)
{
    char *text = NULL;
    esp_err_t err;

    if (argc < 5) {
        printf("Usage: auto_emit_message <source> <channel> <chat_id> <text>\n");
        return 1;
    }

    text = join_args_from(argc, argv, 4);
    if (!text) {
        printf("Out of memory\n");
        return 1;
    }

    err = claw_im_session_publish_message(app_im_session_get(), argv[1], argv[2], argv[3],
                                          CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, text, "console", "cli-msg");
    if (err != ESP_OK) {
        printf("auto_emit_message failed: %s\n", esp_err_to_name(err));
        free(text);
        return 1;
    }

    printf("message event published via %s to %s:%s\n", argv[1], argv[2], argv[3]);
    free(text);
    return 0;
}

static int cmd_auto_emit_trigger(int argc, char **argv)
{
    esp_err_t err;

    if (argc != 5) {
        printf("Usage: auto_emit_trigger <source> <event_type> <event_key> <payload_json>\n");
        return 1;
    }

    {
        cJSON *json = cJSON_Parse(argv[4]);

        if (!json || !cJSON_IsObject(json)) {
            cJSON_Delete(json);
            printf("payload_json must be a JSON object\n");
            return 1;
        }
        cJSON_Delete(json);
    }

    err = app_event_router_publish_trigger(argv[1], argv[2], argv[3], argv[4]);
    if (err != ESP_OK) {
        printf("auto_emit_trigger failed: %s\n", esp_err_to_name(err));
        return 1;
    }

    printf("trigger event published via %s type=%s key=%s\n", argv[1], argv[2], argv[3]);
    return 0;
}

static int cmd_auto(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: auto <reload|rules|rule|add_rule|update_rule|delete_rule|last|emit_message|emit_trigger> ...\n");
        return 1;
    }

    if (strcmp(argv[1], "reload") == 0) {
        return cmd_auto_reload(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "rules") == 0) {
        return cmd_auto_rules(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "rule") == 0) {
        return cmd_auto_rule(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "last") == 0) {
        return cmd_auto_last(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "add_rule") == 0) {
        return cmd_auto_add_rule(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "update_rule") == 0) {
        return cmd_auto_update_rule(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "delete_rule") == 0) {
        return cmd_auto_delete_rule(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "emit_message") == 0) {
        return cmd_auto_emit_message(argc - 1, &argv[1]);
    }
    if (strcmp(argv[1], "emit_trigger") == 0) {
        return cmd_auto_emit_trigger(argc - 1, &argv[1]);
    }

    printf("Unknown auto subcommand: %s\n", argv[1]);
    printf("Usage: auto <reload|rules|rule|add_rule|update_rule|delete_rule|last|emit_message|emit_trigger> ...\n");
    return 1;
}

static int cmd_skill(int argc, char **argv)
{
    char *output;
    esp_err_t err;

    if (argc < 2) {
        printf("Usage: skill <list|catalog|load|reload> [skill_id]\n");
        return 1;
    }
    if (strcmp(argv[1], "reload") == 0) {
        err = claw_skill_reload_registry();
        printf("%s\n", err == ESP_OK ? "Skills reloaded" : esp_err_to_name(err));
        return err == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "load") == 0 && argc < 3) {
        printf("Usage: skill load <skill_id>\n");
        return 1;
    }

    output = calloc(1, SKILL_OUTPUT_BUF_SIZE);
    if (!output) {
        printf("Out of memory\n");
        return 1;
    }
    if (strcmp(argv[1], "list") == 0) {
        err = claw_skill_read_skills_list(output, SKILL_OUTPUT_BUF_SIZE);
    } else if (strcmp(argv[1], "catalog") == 0) {
        err = claw_skill_render_catalog_json(output, SKILL_OUTPUT_BUF_SIZE);
    } else if (strcmp(argv[1], "load") == 0) {
        err = claw_skill_read_document(argv[2], output, SKILL_OUTPUT_BUF_SIZE);
    } else {
        free(output);
        printf("Usage: skill <list|catalog|load|reload> [skill_id]\n");
        return 1;
    }

    if (err == ESP_OK) {
        printf("%s\n", output);
    } else {
        printf("skill %s failed: %s\n", argv[1], esp_err_to_name(err));
    }
    free(output);
    return err == ESP_OK ? 0 : 1;
}

static esp_err_t register_service_cli_commands(void)
{
#if CONFIG_APP_CLAW_LUA_RUNTIME
    ESP_RETURN_ON_ERROR(register_lua(app_lua_runtime_get()), TAG, "Register Lua console");
#endif
#if CONFIG_APP_CLAW_SCHEDULER
    if (app_scheduler_get())
        ESP_RETURN_ON_ERROR(register_scheduler(app_scheduler_get()), TAG, "Register scheduler console");
#endif
    return ESP_OK;
}

/* Copy registry state before printing, without holding its lock. */
static int cmd_hwmap(int argc, char **argv)
{
    const char *resource = NULL;
    if (argc != 1) {
        if (argc != 3 || strcmp(argv[1], "query") != 0) {
            printf("Usage: hwmap [query <resource>]\n");
            return 1;
        }
        resource = argv[2];
    }
    size_t count = 0;
    size_t capacity = 0;
    claw_hw_entry_t *entries = NULL;
    esp_err_t err = ESP_OK;
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        err = claw_hw_registry_query(s_cli->hardware, resource, entries, capacity, &count);
        if (err != ESP_ERR_INVALID_SIZE)
            break;
        free(entries);
        entries = calloc(count, sizeof(*entries));
        if (!entries) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        capacity = count;
    }
    if (err == ESP_OK) {
        printf("%-28s %-10s %-9s %-10s %s\n", "RESOURCE", "SHARING", "USE_COUNT", "CLAIM_ID", "USED_BY");
        for (size_t i = 0; i < count; i++) {
            const claw_hw_entry_t *entry = &entries[i];
            printf("%-28s %-10s %-9u %-10" PRIu64 " %s\n", entry->resource,
                   entry->policy == CLAW_HW_SHARED ? "SHARED" : "EXCLUSIVE", (unsigned)entry->users, entry->claim_id,
                   entry->owner[0] ? entry->owner : "(free)");
        }
        printf("(%u rows)\n", (unsigned)count);
    } else {
        printf("hwmap: %s\n", esp_err_to_name(err));
    }
    free(entries);
    return err == ESP_OK ? 0 : 1;
}

static esp_err_t register_commands(void *ctx)
{
    (void)ctx;
    ESP_RETURN_ON_ERROR(register_service_cli_commands(), TAG, "Register service console commands");
    {
        esp_console_cmd_t ask_cmd = {
            .command = "ask",
            .help = "Submit a multi-turn prompt using the current session: ask <prompt>",
            .func = cmd_ask,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&ask_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t ask_once_cmd = {
            .command = "ask_once",
            .help = "Submit a single-turn prompt without session history: ask_once <prompt>",
            .func = cmd_ask_once,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&ask_once_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t session_cmd = {
            .command = "session",
            .help = "Show, create, or switch numeric sessions: session [new|id]",
            .func = cmd_session,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&session_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t respond_cmd = {
            .command = "respond",
            .help = "Respond to the current agent input request: respond <answer>",
            .func = cmd_respond,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&respond_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t skill_cmd = {
            .command = "skill",
            .help = "Skill operations: skill <list|catalog|load|reload> [skill_id]",
            .func = cmd_skill,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&skill_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t auto_cmd = {
            .command = "auto",
            .help = "Automation operations: auto "
                    "<reload|rules|rule|add_rule|update_rule|delete_rule|last|emit_message|emit_trigger> ...",
            .func = cmd_auto,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&auto_cmd), TAG, "Register console command");
    }

    {
        esp_console_cmd_t hwmap_cmd = {
            .command = "hwmap",
            .help = "Dump the hardware lease registry: hwmap [query <resource>]",
            .func = cmd_hwmap,
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&hwmap_cmd), TAG, "Register console command");
    }

    return ESP_OK;
}
esp_err_t app_claw_cli_start(claw_hw_registry_handle_t registry)
{
    if (!registry)
        return ESP_ERR_INVALID_ARG;
    if (atomic_load(&s_cli))
        return ESP_ERR_INVALID_STATE;
    cli_state_t *cli = calloc(1, sizeof(*cli));
    if (!cli)
        return ESP_ERR_NO_MEM;
    esp_err_t err = app_cli_mailbox_create(&cli->mailbox);
    if (err != ESP_OK) {
        free(cli);
        return err;
    }
    cli->hardware = registry;
    atomic_store(&s_cli, cli);
    err = app_console_create(&(app_console_config_t){.register_commands = register_commands}, &cli->console);
    if (err == ESP_OK)
        err = app_console_start(cli->console);
    // On failure the application rollback owns this state until all possible
    // Agent callbacks and the console worker have quiesced.
    return err;
}
void app_claw_cli_request_stop(void)
{
    cli_state_t *cli = atomic_load(&s_cli);
    if (cli && cli->console)
        (void)app_console_request_stop(cli->console);
}
esp_err_t app_claw_cli_join(uint32_t timeout_ms)
{
    cli_state_t *cli = atomic_load(&s_cli);
    return cli && cli->console ? app_console_join(cli->console, timeout_ms) : ESP_OK;
}
esp_err_t app_claw_cli_delete(void)
{
    cli_state_t *cli = atomic_load(&s_cli);
    if (!cli)
        return ESP_OK;
    esp_err_t err = app_console_delete(cli->console);
    if (err != ESP_OK)
        return err;
    atomic_store(&s_cli, NULL);
    app_cli_mailbox_delete(cli->mailbox);
    free(cli);
    return ESP_OK;
}
